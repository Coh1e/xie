/* Windows/COM include order and C-mode helpers.
 * COBJMACROS must precede dwrite.h or the IDWriteFactory_* helpers vanish. */
#ifndef XIE_UI_COMPAT_H
#define XIE_UI_COMPAT_H

#define COBJMACROS

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>

#endif /* XIE_UI_COMPAT_H */
