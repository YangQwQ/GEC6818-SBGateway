// http_client.c - 修复版，正确处理HTTP响应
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

#define MAX_HEADER_SIZE 4096
#define MAX_RESPONSE_SIZE 1048576 // 1MB

// 解析URL
typedef struct {
  char host[256];
  int port;
  char path[1024];
} url_parts_t;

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
  // 格式: http://host:port/path
  const char *p = url;

  // 跳过 http://
  if (strncmp(p, "http://", 7) == 0) {
    p += 7;
  } else if (strncmp(p, "https://", 8) == 0) {
    printf("不支持HTTPS\n");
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
    if (host_len >= sizeof(parts->host)) {
      printf("主机名太长\n");
      return false;
    }
    strncpy(parts->host, p, host_len);
    parts->host[host_len] = '\0';

    parts->port = atoi(colon + 1);
    p = slash;
  } else {
    // 没有端口号，使用默认80
    int host_len = slash - p;
    if (host_len >= sizeof(parts->host)) {
      printf("主机名太长\n");
      return false;
    }
    strncpy(parts->host, p, host_len);
    parts->host[host_len] = '\0';

    parts->port = 80;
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

  printf("连接到 %s:%d%s\n", parts.host, parts.port, parts.path);

  // 连接到服务器
  sockfd = connect_to_host(parts.host, parts.port, timeout_sec);
  if (sockfd < 0) {
    return NULL;
  }

  // 构建HTTP请求
  int len = 0;
  const char *method_str = method_to_string(method);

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
  if (body && strlen(body) > 0) {
    len += snprintf(request + len, sizeof(request) - len, "Content-Length: %zu\r\n", strlen(body));
  }

  // 结束请求头
  len += snprintf(request + len, sizeof(request) - len, "\r\n");

  // 添加请求体
  if (body && strlen(body) > 0) {
    len += snprintf(request + len, sizeof(request) - len, "%s", body);
  }

  // 发送请求
  if (send(sockfd, request, len, 0) < 0) {
    printf("发送请求失败: %s\n", strerror(errno));
    close(sockfd);
    return NULL;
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