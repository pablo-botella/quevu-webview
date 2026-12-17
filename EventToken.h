/*
 * EventToken.h - the one type WebView2.h wants from the header of this
 * name in the Windows SDK. MinGW has it as eventtoken.h, which a system
 * that tells capitals apart does not find, and in some versions not at all.
 */
#ifndef __eventtoken_h__
#define __eventtoken_h__

#include <stdint.h>

typedef struct EventRegistrationToken {
    int64_t value;
} EventRegistrationToken;

#endif
