#ifndef QM_UI_COM_GUIDS_H
#define QM_UI_COM_GUIDS_H

#include "compat.h"

/* mingw's libdwrite.a does not define IID_IDWriteFactory; dwrite.h only
 * declares it via DEFINE_GUID, which allocates nothing without INITGUID.
 * Defining INITGUID instead would collide with libuuid.a's ID2D1Factory. */
extern const IID QM_IID_IDWriteFactory;

#endif /* QM_UI_COM_GUIDS_H */
