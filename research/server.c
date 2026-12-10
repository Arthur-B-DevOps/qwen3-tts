/* Sequential, loopback-only research HTTP transport for the upstream C engine. */
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET socket_t;
#define BAD_SOCKET INVALID_SOCKET
#define socket_close closesocket
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <unistd.h>
#include <signal.h>
#include <strings.h>
typedef int socket_t;
#define BAD_SOCKET -1
#define socket_close close
#endif

#include <limits.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "qwen_json.h"
#include "qwen_tts.h"

#define REQUEST_SIZE 16384
#define RATE 24000

static int send_bytes(socket_t fd, const char *src, size_t left) {
    while (left) {
        int sent = (int)send(fd, src, left > INT_MAX ? INT_MAX : (int)left, 0);
        if (sent <= 0) return -1;
        left -= (size_t)sent;
        src += sent;
    }
    return 0;
}

static void respond(socket_t fd, const char *status) {
    char head[128];
    int n = snprintf(head, sizeof head, "HTTP/1.1 %s\r\nContent-Length: 0\r\nConnection: close\r\n\r\n", status);
    if (n > 0 && (size_t)n < sizeof head) send_bytes(fd, head, (size_t)n);
}

static void timeout(socket_t fd) {
#ifdef _WIN32
    DWORD value = 5000;
#else
    struct timeval value = {5, 0};
#endif
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, (const char *)&value, sizeof value);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, (const char *)&value, sizeof value);
}

typedef struct { socket_t fd; atomic_int gone; int chunks; } stream_t;

static int cancelled(void *arg) {
    stream_t *stream = arg;
    if (atomic_load(&stream->gone)) return 1;
    fd_set set;
    FD_ZERO(&set);
    FD_SET(stream->fd, &set);
    struct timeval immediate = {0, 0};
#ifdef _WIN32
    int ready = select(0, &set, NULL, NULL, &immediate);
#else
    int ready = select(stream->fd + 1, &set, NULL, NULL, &immediate);
#endif
    if (ready > 0) {
        char unused;
        if (recv(stream->fd, &unused, 1, MSG_PEEK) <= 0)
            atomic_store(&stream->gone, 1);
    }
    return atomic_load(&stream->gone);
}

static int emit_pcm(const float *samples, int count, void *arg) {
    stream_t *stream = arg;
    if (count <= 0) return 0;
    char pcm[8192 * 2];
    for (int offset = 0; offset < count;) {
        int batch = count - offset;
        if (batch > 8192) batch = 8192;
        for (int i = 0; i < batch; i++) {
            float v = samples[offset + i];
            int16_t s = (int16_t)(fmaxf(-1.0f, fminf(1.0f, v)) * 32767.0f);
            pcm[2 * i] = (char)((uint16_t)s & 255);
            pcm[2 * i + 1] = (char)((uint16_t)s >> 8);
        }
        char size[32];
        int n = snprintf(size, sizeof size, "%x\r\n", (unsigned)batch * 2);
        if (send_bytes(stream->fd, size, (size_t)n) ||
            send_bytes(stream->fd, pcm, (size_t)batch * 2) ||
            send_bytes(stream->fd, "\r\n", 2)) {
            atomic_store(&stream->gone, 1);
            return -1;
        }
        stream->chunks++;
        offset += batch;
    }
    return 0;
}

/* Parse only a bounded, Content-Length framed request, with no pipelining. */
static void request(socket_t fd, qwen_tts_ctx_t *model) {
    char input[REQUEST_SIZE];
    size_t length = 0;
    char *end = NULL;
    do {
        int received = recv(fd, input + length, (int)(sizeof input - length - 1), 0);
        if (received <= 0) return;
        length += (size_t)received;
        input[length] = 0;
        end = strstr(input, "\r\n\r\n");
    } while (!end && length < sizeof input - 1);
    if (!end) { respond(fd, "431 Request Header Fields Too Large"); return; }
    size_t header_size = (size_t)(end + 4 - input);
    char *line = strstr(input, "\r\n");
    if (!line) { respond(fd, "400 Bad Request"); return; }
    *line = 0;
    if (!strcmp(input, "GET /health HTTP/1.1")) { respond(fd, "200 OK"); return; }
    int speech_route = !strcmp(input, "POST /v1/audio/speech HTTP/1.1");
    long body_size = -1;
    int json = 0, origin = 0;
    for (char *key = line + 2; key < end; key = line + 2) {
        line = strstr(key, "\r\n");
        if (!line || line > end) { respond(fd, "400 Bad Request"); return; }
        *line = 0;
        char *value = strchr(key, ':');
        if (!value) { respond(fd, "400 Bad Request"); return; }
        *value++ = 0;
        while (*value == ' ' || *value == '\t') value++;
        if (!strcasecmp(key, "Content-Length")) {
            char *rest;
            long n = strtol(value, &rest, 10);
            if (body_size >= 0 || n <= 0 || n > 8192 || *rest) {
                respond(fd, "400 Bad Request"); return;
            }
            body_size = n;
        } else if (!strcasecmp(key, "Transfer-Encoding")) {
            respond(fd, "400 Bad Request"); return;
        } else if (!strcasecmp(key, "Origin")) {
            origin = 1;
        } else if (!strcasecmp(key, "Content-Type")) {
            json = !strcasecmp(value, "application/json");
        }
    }
    if (!json || body_size <= 0 || header_size + (size_t)body_size >= sizeof input) {
        respond(fd, "400 Bad Request"); return;
    }
    while (length < header_size + (size_t)body_size) {
        int n = recv(fd, input + length, (int)(header_size + (size_t)body_size - length), 0);
        if (n <= 0) return;
        length += (size_t)n;
    }
    input[header_size + (size_t)body_size] = 0;
    /* Winsock can reset a connection closed with unread request data. Drain a
     * valid request body before rejecting the route or Origin. */
    if (!speech_route) { respond(fd, "404 Not Found"); return; }
    if (origin) { respond(fd, "400 Bad Request"); return; }
    const char *body = input + header_size;
    char *text = NULL, *voice = NULL, *language = NULL, *format = NULL;
    int valid = qwen_json_extract_string(body, "input", &text, NULL) == QWEN_JSON_STRING_VALID
             && *text && strlen(text) <= 2048
             && qwen_json_extract_string(body, "voice", &voice, NULL) != QWEN_JSON_STRING_INVALID
             && qwen_json_extract_string(body, "language", &language, NULL) != QWEN_JSON_STRING_INVALID
             && qwen_json_extract_string(body, "response_format", &format, NULL) != QWEN_JSON_STRING_INVALID;
    int speaker = valid ? qwen_tts_resolve_speaker(model, voice ? voice : "serena") : -1;
    if (!valid || speaker < 0 || (format && strcmp(format, "pcm"))
        || (language && strcmp(language, "auto") && qwen_tts_language_id(language) < 0)) {
        respond(fd, "400 Bad Request");
        goto cleanup;
    }
    static const char head[] = "HTTP/1.1 200 OK\r\nContent-Type: audio/pcm\r\n"
        "X-Sample-Rate: 24000\r\nX-PCM-Format: s16le\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n";
    if (!send_bytes(fd, head, sizeof head - 1)) {
        stream_t stream = {.fd=fd};
        qwen_tts_set_speaker(model, speaker);
        qwen_tts_set_language(model, language ? language : "auto");
        model->seed = 42;
        model->cancel_cb = cancelled;
        model->cancel_cb_userdata = &stream;
        qwen_tts_set_audio_callback(model, emit_pcm, &stream);
        float *audio = NULL;
        int samples = 0;
        int rc = qwen_tts_generate(model, text, &audio, &samples);
        free(audio);
        qwen_tts_set_audio_callback(model, NULL, NULL);
        model->cancel_cb = NULL;
        model->cancel_cb_userdata = NULL;
        if (!rc && samples > 0 && stream.chunks && !atomic_load(&stream.gone))
            send_bytes(fd, "0\r\n\r\n", 5);
    }
cleanup:
    free(text); free(voice); free(language); free(format);
}

int main(int argc, char **argv) {
    if (argc != 3) { fprintf(stderr, "usage: %s MODEL_DIR PORT\n", argv[0]); return 2; }
    char *rest;
    long port = strtol(argv[2], &rest, 10);
    if (*rest || port < 0 || port > 65535) return 2;
#ifdef _WIN32
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data)) return 3;
#else
    signal(SIGPIPE, SIG_IGN);
#endif
    qwen_check_runtime_isa();
    qwen_set_threads(4);
    qwen_tts_ctx_t *model = qwen_tts_load_ex(argv[1], 1, 1, 0);
    if (!model) return 4;
    model->stream = 1;
    model->stream_chunk_frames = 4;
    model->max_tokens = 750;
    socket_t listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == BAD_SOCKET) return 5;
#ifdef _WIN32
    BOOL exclusive = TRUE;
    if (setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&exclusive, sizeof exclusive))
        return 5;
#endif
    struct sockaddr_in local = {.sin_family=AF_INET, .sin_port=htons((uint16_t)port)};
    local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(listener, (struct sockaddr *)&local, sizeof local) || listen(listener, 4)) return 6;
#ifdef _WIN32
    int size = sizeof local;
#else
    socklen_t size = sizeof local;
#endif
    if (getsockname(listener, (struct sockaddr *)&local, &size)) return 6;
    printf("READY 127.0.0.1 %u\n", (unsigned)ntohs(local.sin_port));
    fflush(stdout);
    for (;;) {
        socket_t client = accept(listener, NULL, NULL);
        if (client == BAD_SOCKET) break;
        timeout(client);
        request(client, model);
        socket_close(client);
    }
    socket_close(listener);
    qwen_tts_unload(model);
#ifdef _WIN32
    WSACleanup();
#endif
    return 0;
}
