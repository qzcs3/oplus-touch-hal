#pragma once

#include <android/binder_ibinder.h>

#ifdef __cplusplus
extern "C" {
#endif

void AIBinder_markVintfStability(AIBinder* binder);
void AIBinder_markSystemStability(AIBinder* binder);
void AIBinder_markVendorStability(AIBinder* binder);

#ifndef FLAG_PRIVATE_LOCAL
#define FLAG_PRIVATE_LOCAL ((binder_flags_t)0x10000000u)
#endif

#ifdef __cplusplus
}
#endif
