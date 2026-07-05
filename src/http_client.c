// http_client.c - 支持 HTTP 和 HTTPS (mbedTLS)
#include "http_client.h"
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#ifdef USE_MBEDTLS
#include <mbedtls/ssl.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/error.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/debug.h>
#endif

#define MAX_HEADER_SIZE 8192
#define MAX_RESPONSE_SIZE 1048576 // 1MB

// 解析URL
typedef struct {
  char host[256];
  int port;
  char path[1024];
  bool is_https;
} url_parts_t;

#ifdef USE_MBEDTLS
// mbedTLS 全局上下文
static mbedtls_entropy_context  g_mbedtls_entropy;
static mbedtls_ctr_drbg_context g_mbedtls_ctr_drbg;
static bool g_mbedtls_ready = false;

bool http_client_global_init(void) {
    if (g_mbedtls_ready) return true;

    mbedtls_entropy_init(&g_mbedtls_entropy);
    mbedtls_ctr_drbg_init(&g_mbedtls_ctr_drbg);

    const char *pers = "sb_gateway_http";
    if (mbedtls_ctr_drbg_seed(&g_mbedtls_ctr_drbg, mbedtls_entropy_func,
                              &g_mbedtls_entropy,
                              (const unsigned char *)pers, strlen(pers)) != 0) {
        printf("mbedTLS: ctr_drbg 种子初始化失败\n");
        return false;
    }

    g_mbedtls_ready = true;
    printf("mbedTLS 全局上下文初始化成功\n");
    return true;
}

void http_client_global_cleanup(void) {
    if (!g_mbedtls_ready) return;
    mbedtls_ctr_drbg_free(&g_mbedtls_ctr_drbg);
    mbedtls_entropy_free(&g_mbedtls_entropy);
    g_mbedtls_ready = false;
}
#else
bool http_client_global_init(void) {
    printf("HTTP客户端: 未编译HTTPS支持\n");
    return true;
}
void http_client_global_cleanup(void) {}
#endif

// 跳过空白字符
static char *skip_whitespace(char *str) {
  while (*str && isspace((unsigned char)*str)) {
    str++;
  }
  return str;
}

// 解析分块传输编码
static char *parse_chunked_response(char *response, size_t response_size, size_t *body_size) {
  char *body = NULL;
  char *ptr = response;

  *body_size = 0;

  while (ptr < response + response_size) {
    // 读取块大小（十六进制）
    char *chunk_size_end = strstr(ptr, "\r\n");
    if (!chunk_size_end)
      break;

    *chunk_size_end = '\0';
    long chunk_size = strtol(ptr, NULL, 16);
    *chunk_size_end = '\r';

    if (chunk_size == 0) {
      // 最后一块
      break;
    }

    ptr = chunk_size_end + 2; // 跳过 \r\n

    if (ptr + chunk_size + 2 > response + response_size) {
      break; // 数据不完整
    }

    // 复制块数据
    if (!body) {
      body = malloc(chunk_size + 1);
      if (!body)
        return NULL;
      memcpy(body, ptr, chunk_size);
      *body_size = chunk_size;
    } else {
      char *new_body = realloc(body, *body_size + chunk_size + 1);
      if (!new_body) {
        free(body);
        return NULL;
      }
      body = new_body;
      memcpy(body + *body_size, ptr, chunk_size);
      *body_size += chunk_size;
    }

    ptr += chunk_size + 2; // 跳过块数据和 \r\n
  }

  if (body) {
    body[*body_size] = '\0';
  }

  return body;
}

static bool parse_url(const char *url, url_parts_t *parts) {
  // 格式: http(s)://host:port/path
  const char *p = url;

  memset(parts, 0, sizeof(*parts));

  // 检查协议
  if (strncmp(p, "https://", 8) == 0) {
    parts->is_https = true;
    p += 8;
  } else if (strncmp(p, "http://", 7) == 0) {
    parts->is_https = false;
    p += 7;
  } else {
    printf("不支持的协议\n");
    return false;
  }

  // 提取host和port
  const char *colon = strchr(p, ':');
  const char *slash = strchr(p, '/');

  if (!slash) {
    slash = p + strlen(p);
  }

  if (colon && colon < slash) {
    // 有端口号
    int host_len = colon - p;
    if (host_len >= (int)sizeof(parts->host)) {
      printf("主机名太长\n");
      return false;
    }
    strncpy(parts->host, p, host_len);
    parts->host[host_len] = '\0';

    parts->port = atoi(colon + 1);
    p = slash;
  } else {
    // 没有端口号，使用默认端口
    int host_len = slash - p;
    if (host_len >= (int)sizeof(parts->host)) {
      printf("主机名太长\n");
      return false;
    }
    strncpy(parts->host, p, host_len);
    parts->host[host_len] = '\0';

    parts->port = parts->is_https ? 443 : 80;
    p = slash;
  }

  // 提取路径
  if (*p == '\0') {
    strcpy(parts->path, "/");
  } else {
    strncpy(parts->path, p, sizeof(parts->path) - 1);
    parts->path[sizeof(parts->path) - 1] = '\0';
  }

  return true;
}

static const char *method_to_string(http_method_t method) {
  switch (method) {
  case HTTP_GET:
    return "GET";
  case HTTP_POST:
    return "POST";
  case HTTP_PUT:
    return "PUT";
  case HTTP_DELETE:
    return "DELETE";
  default:
    return "GET";
  }
}

static int connect_to_host(const char *host, int port, int timeout_sec) {
  struct hostent *server;
  struct sockaddr_in serv_addr;
  int sockfd;

  // 创建socket
  sockfd = socket(AF_INET, SOCK_STREAM, 0);
  if (sockfd < 0) {
    printf("创建socket失败: %s\n", strerror(errno));
    return -1;
  }

  // 设置超时
  struct timeval tv;
  tv.tv_sec = timeout_sec;
  tv.tv_usec = 0;
  setsockopt(sockfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(sockfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

  // 解析主机名
  server = gethostbyname(host);
  if (server == NULL) {
    printf("无法解析主机: %s\n", host);
    close(sockfd);
    return -1;
  }

  // 设置服务器地址
  memset(&serv_addr, 0, sizeof(serv_addr));
  serv_addr.sin_family = AF_INET;
  memcpy(&serv_addr.sin_addr.s_addr, server->h_addr, server->h_length);
  serv_addr.sin_port = htons(port);

  // 连接
  if (connect(sockfd, (struct sockaddr *)&serv_addr, sizeof(serv_addr)) < 0) {
    printf("连接失败: %s:%d - %s\n", host, port, strerror(errno));
    close(sockfd);
    return -1;
  }

  return sockfd;
}

#ifdef USE_MBEDTLS
// HTTPS 请求 — 使用 mbedTLS SSL
static http_response_t *https_request(http_method_t method, const url_parts_t *parts,
                                       const char *headers, const char *body, int timeout_sec) {
    mbedtls_net_context server_fd;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    char request[MAX_HEADER_SIZE];
    char *response_buffer = NULL;
    size_t response_size = 0;
    size_t response_capacity = 8192;
    http_response_t *response = NULL;
    bool chunked_encoding = false;
    int content_length = -1;
    int ret;

    if (!g_mbedtls_ready) {
        printf("mbedTLS 未初始化\n");
        return NULL;
    }

    mbedtls_net_init(&server_fd);
    mbedtls_ssl_init(&ssl);
    mbedtls_ssl_config_init(&conf);

    // 连接服务器
    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%d", parts->port);
    ret = mbedtls_net_connect(&server_fd, parts->host, port_str, MBEDTLS_NET_PROTO_TCP);
    if (ret != 0) {
        printf("HTTPS 连接 %s:%s 失败: %d\n", parts->host, port_str, ret);
        goto cleanup_ssl;
    }

    // 设置接收超时
    mbedtls_net_set_block(&server_fd);
    // 由于 mbedTLS net 层不支持直接设置超时，在 socket fd 上设置
    {
        struct timeval tv;
        tv.tv_sec = timeout_sec;
        tv.tv_usec = 0;
        setsockopt(server_fd.fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(server_fd.fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    }

    // SSL 配置
    ret = mbedtls_ssl_config_defaults(&conf,
                MBEDTLS_SSL_IS_CLIENT,
                MBEDTLS_SSL_TRANSPORT_STREAM,
                MBEDTLS_SSL_PRESET_DEFAULT);
    if (ret != 0) {
        printf("SSL 配置默认值失败: %d\n", ret);
        goto cleanup_ssl;
    }

    // 跳过证书验证（生产环境应启用）
    mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_NONE);
    mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &g_mbedtls_ctr_drbg);

    ret = mbedtls_ssl_setup(&ssl, &conf);
    if (ret != 0) {
        printf("SSL setup 失败: %d\n", ret);
        goto cleanup_ssl;
    }

    ret = mbedtls_ssl_set_hostname(&ssl, parts->host);
    if (ret != 0) {
        printf("SSL set_hostname 失败: %d\n", ret);
        goto cleanup_ssl;
    }

    mbedtls_ssl_set_bio(&ssl, &server_fd, mbedtls_net_send, mbedtls_net_recv, NULL);

    // SSL 握手
    while ((ret = mbedtls_ssl_handshake(&ssl)) != 0) {
        if (ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE) {
            char err_buf[256];
            mbedtls_strerror(ret, err_buf, sizeof(err_buf));
            printf("SSL 握手失败: %s\n", err_buf);
            goto cleanup_ssl;
        }
    }

    // 构建 HTTP 请求头（body 单独发送，避免 MAX_HEADER_SIZE 截断大请求体）
    const char *method_str = method_to_string(method);
    size_t body_len = (body && strlen(body) > 0) ? strlen(body) : 0;
    int len = snprintf(request, sizeof(request),
                       "%s %s HTTP/1.1\r\n"
                       "Host: %s\r\n"
                       "Connection: close\r\n"
                       "User-Agent: SBGateway/1.0\r\n",
                       method_str, parts->path, parts->host);

    if (headers) {
        len += snprintf(request + len, sizeof(request) - len, "%s", headers);
        if (headers[strlen(headers) - 1] != '\n') {
            len += snprintf(request + len, sizeof(request) - len, "\r\n");
        }
    }

    if (body_len > 0) {
        len += snprintf(request + len, sizeof(request) - len,
                        "Content-Length: %zu\r\n", body_len);
    }

    len += snprintf(request + len, sizeof(request) - len, "\r\n");

    // 发送请求头
    while ((ret = mbedtls_ssl_write(&ssl, (unsigned char *)request, len)) <= 0) {
        if (ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE) {
            printf("SSL 发送请求头失败: %d\n", ret);
            goto cleanup_ssl;
        }
    }

    // 单独发送请求体（不受 MAX_HEADER_SIZE 限制）
    if (body_len > 0) {
        while ((ret = mbedtls_ssl_write(&ssl, (unsigned char *)body, body_len)) <= 0) {
            if (ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE) {
                printf("SSL 发送请求体失败: %d\n", ret);
                goto cleanup_ssl;
            }
        }
    }

    // 接收响应
    response_buffer = malloc(response_capacity);
    if (!response_buffer) goto cleanup_ssl;

    while (1) {
        if (response_size >= response_capacity - 1) {
            response_capacity *= 2;
            if (response_capacity > MAX_RESPONSE_SIZE) break;
            char *new_buf = realloc(response_buffer, response_capacity);
            if (!new_buf) break;
            response_buffer = new_buf;
        }

        ret = mbedtls_ssl_read(&ssl,
                               (unsigned char *)(response_buffer + response_size),
                               response_capacity - response_size - 1);
        if (ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE) {
            continue;
        }
        if (ret == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || ret <= 0) {
            break;
        }
        response_size += ret;
    }

    if (response_size == 0) {
        free(response_buffer);
        goto cleanup_ssl;
    }

    response_buffer[response_size] = '\0';

    // 以下解析逻辑与 HTTP 相同 — 提取状态行、头部、响应体
    char *header_end = strstr(response_buffer, "\r\n\r\n");
    if (!header_end) {
        header_end = strstr(response_buffer, "\n\n");
        if (header_end) { *header_end = '\0'; header_end += 2; }
    } else {
        *header_end = '\0'; header_end += 4;
    }

    if (!header_end) { free(response_buffer); goto cleanup_ssl; }

    // 解析状态行
    char *first_space = strchr(response_buffer, ' ');
    if (first_space) {
        first_space++;
        char *second_space = strchr(first_space, ' ');
        if (second_space) {
            *second_space = '\0';
            response = calloc(1, sizeof(http_response_t));
            if (response) response->status_code = atoi(first_space);
            *second_space = ' ';
        }
    }

    if (!response) { free(response_buffer); goto cleanup_ssl; }

    // 检查传输编码（HTTP 头字段名不区分大小写）
    {
        char *te = strstr(response_buffer, "Transfer-Encoding:");
        if (!te) te = strstr(response_buffer, "transfer-encoding:");
        if (!te) te = strstr(response_buffer, "TRANSFER-ENCODING:");
        if (te) {
            char *ch = strstr(te, "chunked");
            if (!ch) ch = strstr(te, "Chunked");
            if (!ch) ch = strstr(te, "CHUNKED");
            if (ch) chunked_encoding = true;
        }
    }

    // Content-Length 头大小写不敏感
    char *cl = strstr(response_buffer, "Content-Length:");
    if (!cl) cl = strstr(response_buffer, "content-length:");
    if (!cl) cl = strstr(response_buffer, "CONTENT-LENGTH:");
    if (cl) { cl += 15; cl = skip_whitespace(cl); content_length = atoi(cl); }

    // 处理响应体
    if (chunked_encoding) {
        size_t body_sz;
        char *body_data = parse_chunked_response(header_end,
                           response_size - (header_end - response_buffer), &body_sz);
        if (body_data) { response->body = body_data; response->body_len = body_sz; }
    } else if (content_length > 0) {
        if (content_length <= (int)(response_size - (header_end - response_buffer))) {
            response->body = malloc(content_length + 1);
            if (response->body) {
                memcpy(response->body, header_end, content_length);
                response->body[content_length] = '\0';
                response->body_len = content_length;
            }
        }
    } else {
        size_t body_len = response_size - (header_end - response_buffer);
        response->body = malloc(body_len + 1);
        if (response->body) {
            memcpy(response->body, header_end, body_len);
            response->body[body_len] = '\0';
            response->body_len = body_len;
        }
    }

    // 保存 headers
    size_t hdr_len = header_end - response_buffer;
    response->headers = malloc(hdr_len + 1);
    if (response->headers) {
        memcpy(response->headers, response_buffer, hdr_len);
        response->headers[hdr_len] = '\0';
    }

    free(response_buffer);

cleanup_ssl:
    mbedtls_ssl_close_notify(&ssl);
    mbedtls_ssl_free(&ssl);
    mbedtls_ssl_config_free(&conf);
    mbedtls_net_free(&server_fd);
    return response;
}
#endif /* USE_MBEDTLS */

http_response_t *http_request(http_method_t method, const char *url, const char *headers, const char *body, int timeout_sec) {
  url_parts_t parts;
  int sockfd;
  char request[MAX_HEADER_SIZE];
  char *response_buffer = NULL;
  size_t response_size = 0;
  size_t response_capacity = 8192;
  http_response_t *response = NULL;
  bool chunked_encoding = false;
  int content_length = -1;

  // 解析URL
  if (!parse_url(url, &parts)) {
    return NULL;
  }

#ifdef USE_MBEDTLS
  // HTTPS 走 mbedTLS 路径
  if (parts.is_https) {
    return https_request(method, &parts, headers, body, timeout_sec);
  }
#endif

  printf("连接到 %s:%d%s\n", parts.host, parts.port, parts.path);

  // 连接到服务器
  sockfd = connect_to_host(parts.host, parts.port, timeout_sec);
  if (sockfd < 0) {
    return NULL;
  }

  // 构建HTTP请求头（body 单独发送，避免 MAX_HEADER_SIZE 截断大请求体）
  int len = 0;
  const char *method_str = method_to_string(method);
  size_t body_len = (body && strlen(body) > 0) ? strlen(body) : 0;

  len += snprintf(request + len, sizeof(request) - len, "%s %s HTTP/1.1\r\n", method_str, parts.path);
  len += snprintf(request + len, sizeof(request) - len, "Host: %s:%d\r\n", parts.host, parts.port);
  len += snprintf(request + len, sizeof(request) - len, "Connection: close\r\n");
  len += snprintf(request + len, sizeof(request) - len, "User-Agent: ThingsBoard-REST-Client/1.0\r\n");

  // 添加额外的请求头
  if (headers) {
    len += snprintf(request + len, sizeof(request) - len, "%s", headers);
    // 确保headers以\r\n结尾
    if (headers[strlen(headers) - 1] != '\n') {
      len += snprintf(request + len, sizeof(request) - len, "\r\n");
    }
  }

  // 如果有请求体，添加Content-Length
  if (body_len > 0) {
    len += snprintf(request + len, sizeof(request) - len, "Content-Length: %zu\r\n", body_len);
  }

  // 结束请求头
  len += snprintf(request + len, sizeof(request) - len, "\r\n");

  // 发送请求头
  if (send(sockfd, request, len, 0) < 0) {
    printf("发送请求头失败: %s\n", strerror(errno));
    close(sockfd);
    return NULL;
  }

  // 单独发送请求体（不受 MAX_HEADER_SIZE 限制）
  if (body_len > 0) {
    if (send(sockfd, body, body_len, 0) < 0) {
      printf("发送请求体失败: %s\n", strerror(errno));
      close(sockfd);
      return NULL;
    }
  }

  // 接收响应
  response_buffer = malloc(response_capacity);
  if (!response_buffer) {
    printf("内存分配失败\n");
    close(sockfd);
    return NULL;
  }

  while (1) {
    if (response_size >= response_capacity - 1) {
      // 扩展缓冲区
      response_capacity *= 2;
      if (response_capacity > MAX_RESPONSE_SIZE) {
        printf("响应过大\n");
        free(response_buffer);
        close(sockfd);
        return NULL;
      }
      char *new_buffer = realloc(response_buffer, response_capacity);
      if (!new_buffer) {
        printf("内存重分配失败\n");
        free(response_buffer);
        close(sockfd);
        return NULL;
      }
      response_buffer = new_buffer;
    }

    ssize_t n = recv(sockfd, response_buffer + response_size, response_capacity - response_size - 1, 0);
    if (n < 0) {
      if (errno == EAGAIN || errno == EWOULDBLOCK) {
        break; // 超时
      }
      printf("接收响应失败: %s\n", strerror(errno));
      free(response_buffer);
      close(sockfd);
      return NULL;
    } else if (n == 0) {
      break; // 连接关闭
    }

    response_size += n;
  }

  close(sockfd);

  if (response_size == 0) {
    printf("未收到响应\n");
    free(response_buffer);
    return NULL;
  }

  response_buffer[response_size] = '\0';

  // 解析响应头
  char *header_end = strstr(response_buffer, "\r\n\r\n");
  if (!header_end) {
    header_end = strstr(response_buffer, "\n\n");
    if (header_end) {
      *header_end = '\0';
      header_end += 2;
    }
  } else {
    *header_end = '\0';
    header_end += 4;
  }

  if (!header_end) {
    printf("无效的HTTP响应格式\n");
    free(response_buffer);
    return NULL;
  }

  // 解析状态行
  char *status_line = response_buffer;
  char *first_space = strchr(status_line, ' ');
  if (first_space) {
    first_space++;
    char *second_space = strchr(first_space, ' ');
    if (second_space) {
      *second_space = '\0';
      response = malloc(sizeof(http_response_t));
      if (!response) {
        free(response_buffer);
        return NULL;
      }
      memset(response, 0, sizeof(http_response_t));
      response->status_code = atoi(first_space);
      *second_space = ' ';
    }
  }

  if (!response) {
    printf("无法解析状态行\n");
    free(response_buffer);
    return NULL;
  }

  // 检查传输编码
  char *transfer_encoding = strstr(response_buffer, "Transfer-Encoding:");
  if (transfer_encoding && strstr(transfer_encoding, "chunked")) {
    chunked_encoding = true;
  }

  // 检查内容长度
  char *content_len_str = strstr(response_buffer, "Content-Length:");
  if (content_len_str) {
    content_len_str += 15;
    content_len_str = skip_whitespace(content_len_str);
    content_length = atoi(content_len_str);
  }

  // 处理响应体
  if (chunked_encoding) {
    // 分块传输编码
    size_t body_size;
    char *body_data = parse_chunked_response(header_end, response_size - (header_end - response_buffer), &body_size);
    if (body_data) {
      response->body = body_data;
      response->body_len = body_size;
    }
  } else if (content_length > 0) {
    // 普通Content-Length
    if (content_length <= (int)(response_size - (header_end - response_buffer))) {
      response->body = malloc(content_length + 1);
      if (response->body) {
        memcpy(response->body, header_end, content_length);
        response->body[content_length] = '\0';
        response->body_len = content_length;
      }
    }
  } else {
    // 如果没有Content-Length，使用剩余数据
    size_t body_len = response_size - (header_end - response_buffer);
    response->body = malloc(body_len + 1);
    if (response->body) {
      memcpy(response->body, header_end, body_len);
      response->body[body_len] = '\0';
      response->body_len = body_len;
    }
  }

  // 保存headers
  size_t header_len = header_end - response_buffer;
  response->headers = malloc(header_len + 1);
  if (response->headers) {
    memcpy(response->headers, response_buffer, header_len);
    response->headers[header_len] = '\0';
  }

  free(response_buffer);

  // printf("HTTP响应: %d, body长度: %zu\n", response->status_code, response->body_len);
  // if (response->body && response->body_len > 0) {
  //     printf("内容: %s\n", response->body);
  // }

  return response;
}

void http_response_free(http_response_t *response) {
  if (!response)
    return;

  if (response->body) {
    free(response->body);
  }
  if (response->headers) {
    free(response->headers);
  }
  free(response);
}

http_response_t *http_post_json(const char *url, const char *json_data, const char *extra_headers, int timeout_sec) {
  char headers[2048];
  int len = 0;

  len += snprintf(headers + len, sizeof(headers) - len, "Content-Type: application/json\r\n");

  if (extra_headers) {
    len += snprintf(headers + len, sizeof(headers) - len, "%s", extra_headers);
    if (extra_headers[strlen(extra_headers) - 1] != '\n') {
      len += snprintf(headers + len, sizeof(headers) - len, "\r\n");
    }
  }

  return http_request(HTTP_POST, url, headers, json_data, timeout_sec);
}

http_response_t *http_get(const char *url, const char *headers, int timeout_sec) { return http_request(HTTP_GET, url, headers, NULL, timeout_sec); }