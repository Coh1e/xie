#ifndef XIE_UI_COM_GUIDS_H
#define XIE_UI_COM_GUIDS_H

#include "compat.h"

/* mingw's libdwrite.a does not define IID_IDWriteFactory; dwrite.h only
 * declares it via DEFINE_GUID, which allocates nothing without INITGUID.
 * Defining INITGUID instead would collide with libuuid.a's ID2D1Factory. */
extern const IID XIE_IID_IDWriteFactory;

#endif /* XIE_UI_COM_GUIDS_H */
