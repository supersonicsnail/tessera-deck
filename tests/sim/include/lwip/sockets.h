/* lwIP's BSD sockets are the PC's own here: the virtual panel listens on a real local port (docs/WIFI.md). */
#pragma once
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
