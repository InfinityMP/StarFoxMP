// The mod's texts inside a build (i18n.c), where the builder is `b`:
//   T(K("sfmp.key", "English"))                              the text, the build's until it returns
//   SAY(tone, K("sfmp.key", "Hello {name}"), "name", value)  a paragraph, each {name} replaced by the value after it
#ifndef SFMP_UI_TEXT_H
#define SFMP_UI_TEXT_H

#include "sfmp.h"

#include "sar_ui.h"

#define T(text) sfmp_tr(b, text)
#define SAY(tone, ...) \
    do { \
        char said_[1024]; \
        sfmp_trf(b, said_, sizeof said_, __VA_ARGS__, NULL); \
        b->text(b, tone, said_); \
    } while (0)

#endif
