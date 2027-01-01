#pragma once

#include <cstdio>

// Every command answers with exactly one such line. desense.py waits for it.
#define OK(format, ...) printf("OK " format "\n", ##__VA_ARGS__)
#define FAIL(format, ...) printf("FAIL " format "\n", ##__VA_ARGS__)
