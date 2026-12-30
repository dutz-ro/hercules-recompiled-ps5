#pragma once
/* Force-included for every translation unit on the PS5 build. */
#include <sys/socket.h>
#include <netinet/in.h>
#include <time.h>
#ifndef TIME_UTC
#define TIME_UTC 1
#endif
