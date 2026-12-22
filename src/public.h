/*++

Derived from the Microsoft usbsamp KMDF sample (MS-PL). See LICENSE.

Module Name:

    public.h

Abstract:

    User/kernel shared definitions. Binary compatible with the GravityXR
    UsbStreamDefine.h used by the URXR Connect patched libusb backend
    (GravityXRService\libusb\Reference\UsbStream\Include).

Environment:

    User & Kernel mode

--*/

#ifndef _USB_STREAM_PUBLIC_H
#define _USB_STREAM_PUBLIC_H

#include <initguid.h>

// {a3061700-2169-47f0-8b7f-a2699698d02f}
DEFINE_GUID(GUID_CLASS_USB_STREAM_USB,
0xa3061700, 0x2169, 0x47f0, 0x8b, 0x7f, 0xa2, 0x69, 0x96, 0x98, 0xd0, 0x2f);

#define IOCTL_INDEX             0x0000

#define IOCTL_USBSAMP_GET_CONFIG_DESCRIPTOR CTL_CODE(FILE_DEVICE_UNKNOWN,     \
                                                     IOCTL_INDEX,             \
                                                     METHOD_BUFFERED,         \
                                                     FILE_ANY_ACCESS)

#define IOCTL_USBSAMP_RESET_DEVICE          CTL_CODE(FILE_DEVICE_UNKNOWN,     \
                                                     IOCTL_INDEX + 1,         \
                                                     METHOD_BUFFERED,         \
                                                     FILE_ANY_ACCESS)

#define IOCTL_USBSAMP_RESET_PIPE            CTL_CODE(FILE_DEVICE_UNKNOWN,     \
                                                     IOCTL_INDEX + 2,         \
                                                     METHOD_BUFFERED,         \
                                                     FILE_ANY_ACCESS)

#define USB_STREAM_INVALID_STREAM_ID                0
#define USB_STREAM_MIN_STREAM_ID                    1
#define USB_STREAM_MAX_STREAM_ID                    255

#define USB_STREAM_AUTO_PARALLEL_REQUEST_COUNT      0
#define USB_STREAM_AUTO_LENGTH_PER_REQUEST          0

//
// For pipes whose SuperSpeed endpoint companion descriptor advertises
// MaxStreams > 0, every ReadFile/WriteFile buffer carries this structure
// appended after the data. The byte count passed to ReadFile/WriteFile is
// data length + sizeof(UsbStreamRequest); the byte count returned is the
// number of data bytes transferred.
//
typedef struct UsbStreamRequest
{
    unsigned long StreamId;             // 1 - 255
    unsigned long ParallelRequestCount; // 0: auto
    unsigned long LengthPerRequest;     // 0: auto; otherwise bytes per URB
    unsigned long Reserved;
} UsbStreamRequest, *PUsbStreamRequest;

#endif
