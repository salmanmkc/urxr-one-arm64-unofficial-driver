/*
 * usbstream_probe - checks that the ARM64 UsbStreamDriver binds and talks to the glasses.
 *
 *   usbstream_probe            enumerate devices, dump descriptors, open every pipe
 *   usbstream_probe --read     additionally try one 64 KiB read on each bulk IN pipe
 *                              (stream 1 on stream pipes), 2 s timeout
 *
 * Uses the same discovery path as the vendor libusb UsbStream backend.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <setupapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "..\src\public.h"

#pragma comment(lib, "setupapi.lib")

#define DESC_BUF 256

typedef struct {
    UCHAR Address;
    UCHAR Attributes;
    USHORT MaxPacket;
    UCHAR MaxStreams;   /* log2 from companion, 0 = none */
} EP_INFO;

static const char *XferType(UCHAR a)
{
    static const char *t[] = { "control", "isoch", "bulk", "interrupt" };
    return t[a & 3];
}

static int ParseDescriptors(const UCHAR *buf, DWORD len, EP_INFO *eps, int maxEps)
{
    DWORD off = 0;
    int n = 0;

    while (off + 2 <= len) {
        UCHAR bLength = buf[off], bType = buf[off + 1];
        if (bLength < 2 || off + bLength > len) {
            printf("    !! malformed descriptor at offset %lu\n", off);
            break;
        }
        switch (bType) {
        case 0x02:
            printf("    CONFIG  wTotalLength=%u numInterfaces=%u\n",
                   *(const USHORT *)&buf[off + 2], buf[off + 4]);
            break;
        case 0x04:
            printf("    IFACE   #%u alt=%u class=%02x/%02x/%02x endpoints=%u\n",
                   buf[off + 2], buf[off + 3], buf[off + 5], buf[off + 6], buf[off + 7], buf[off + 4]);
            break;
        case 0x05:
            if (n < maxEps) {
                eps[n].Address = buf[off + 2];
                eps[n].Attributes = buf[off + 3];
                eps[n].MaxPacket = *(const USHORT *)&buf[off + 4];
                eps[n].MaxStreams = 0;
                printf("    EP      PIPE%02d addr=0x%02x %s %s maxPacket=%u\n", n,
                       eps[n].Address, (eps[n].Address & 0x80) ? "IN " : "OUT",
                       XferType(eps[n].Attributes), eps[n].MaxPacket);
                n++;
            }
            break;
        case 0x30:
            if (n > 0) {
                EP_INFO *e = &eps[n - 1];
                if ((e->Attributes & 3) == 2)
                    e->MaxStreams = buf[off + 3] & 0x1f;
                printf("    SSCOMP  maxBurst=%u bmAttributes=0x%02x%s\n", buf[off + 2], buf[off + 3],
                       e->MaxStreams ? "  <-- bulk streams" : "");
                if (e->MaxStreams)
                    printf("            MaxStreams = %u (2^%u)\n", 1u << e->MaxStreams, e->MaxStreams);
            }
            break;
        default:
            printf("    !! descriptor type 0x%02x - vendor libusb parser rejects this\n", bType);
            break;
        }
        off += bLength;
    }
    return n;
}

static void TryRead(const char *pipePath, const EP_INFO *e)
{
    const DWORD dataLen = 64 * 1024;
    DWORD total = dataLen + (e->MaxStreams ? (DWORD)sizeof(UsbStreamRequest) : 0);
    UCHAR *buf = (UCHAR *)calloc(1, total);
    OVERLAPPED ov = { 0 };
    HANDLE h;
    DWORD got = 0;

    if (!buf)
        return;
    h = CreateFileA(pipePath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                    OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        printf("      read: open failed (%lu)\n", GetLastError());
        free(buf);
        return;
    }
    if (e->MaxStreams) {
        UsbStreamRequest *r = (UsbStreamRequest *)(buf + dataLen);
        r->StreamId = 1;
        r->ParallelRequestCount = 0;
        r->LengthPerRequest = dataLen;
        r->Reserved = 0;
    }
    ov.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!ReadFile(h, buf, total, NULL, &ov) && GetLastError() != ERROR_IO_PENDING) {
        DWORD err = GetLastError();
        printf("      read: failed immediately (%lu)%s\n", err,
               err == ERROR_NOT_SUPPORTED ? "  <-- streams not open (controller lacks stream support?)" : "");
    } else if (WaitForSingleObject(ov.hEvent, 2000) == WAIT_TIMEOUT) {
        CancelIoEx(h, &ov);
        GetOverlappedResult(h, &ov, &got, TRUE);
        printf("      read: no data within 2 s (cancelled cleanly) - normal if the host app must start the stream\n");
    } else if (GetOverlappedResult(h, &ov, &got, FALSE)) {
        DWORD i;
        printf("      read: OK, %lu bytes. First bytes:", got);
        for (i = 0; i < got && i < 16; i++)
            printf(" %02x", buf[i]);
        printf("\n");
    } else {
        printf("      read: completed with error %lu\n", GetLastError());
    }
    CloseHandle(ov.hEvent);
    CloseHandle(h);
    free(buf);
}

int main(int argc, char **argv)
{
    BOOL doRead = argc > 1 && _stricmp(argv[1], "--read") == 0;
    HDEVINFO set;
    SP_DEVICE_INTERFACE_DATA ifd;
    DWORD idx, found = 0;

#if defined(_M_ARM64)
    printf("usbstream_probe (ARM64 native)\n");
#elif defined(_M_X64)
    printf("usbstream_probe (x64 - under Prism on ARM64 this exercises the emulated path)\n");
#endif

    set = SetupDiGetClassDevsA(&GUID_CLASS_USB_STREAM_USB, NULL, NULL,
                               DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) {
        printf("SetupDiGetClassDevs failed (%lu)\n", GetLastError());
        return 1;
    }

    ifd.cbSize = sizeof(ifd);
    for (idx = 0; SetupDiEnumDeviceInterfaces(set, NULL, &GUID_CLASS_USB_STREAM_USB, idx, &ifd); idx++) {
        DWORD need = 0;
        SP_DEVINFO_DATA dev;
        PSP_DEVICE_INTERFACE_DETAIL_DATA_A det;
        char service[128] = "";
        UCHAR desc[DESC_BUF];
        DWORD got = 0;
        EP_INFO eps[32];
        int nEps, i;
        HANDLE h;

        dev.cbSize = sizeof(dev);
        SetupDiGetDeviceInterfaceDetailA(set, &ifd, NULL, 0, &need, NULL);
        det = (PSP_DEVICE_INTERFACE_DETAIL_DATA_A)malloc(need);
        if (!det)
            break;
        det->cbSize = sizeof(*det);
        if (!SetupDiGetDeviceInterfaceDetailA(set, &ifd, det, need, NULL, &dev)) {
            free(det);
            continue;
        }
        found++;
        SetupDiGetDeviceRegistryPropertyA(set, &dev, SPDRP_SERVICE, NULL, (PBYTE)service,
                                          sizeof(service), NULL);
        printf("\nDevice %lu: %s\n  service: %s%s\n", idx, det->DevicePath, service,
               strcmp(service, "UsbStreamDriver") ? "  !! libusb requires exactly 'UsbStreamDriver'" : "");

        h = CreateFileA(det->DevicePath, GENERIC_READ | GENERIC_WRITE,
                        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            printf("  open device failed (%lu)\n", GetLastError());
            free(det);
            continue;
        }
        memset(desc, 0, sizeof(desc));
        if (!DeviceIoControl(h, IOCTL_USBSAMP_GET_CONFIG_DESCRIPTOR, desc, sizeof(desc), desc,
                             sizeof(desc), &got, NULL)) {
            printf("  GET_CONFIG_DESCRIPTOR failed (%lu)\n", GetLastError());
            CloseHandle(h);
            free(det);
            continue;
        }
        CloseHandle(h);
        printf("  configuration descriptor (%lu bytes):\n", got);
        nEps = ParseDescriptors(desc, got, eps, 32);

        for (i = 0; i < nEps; i++) {
            char pipePath[1024];
            BOOL in = (eps[i].Address & 0x80) != 0;
            HANDLE p;

            snprintf(pipePath, sizeof(pipePath), "%s\\PIPE%02d", det->DevicePath, i);
            p = CreateFileA(pipePath, in ? GENERIC_READ : GENERIC_WRITE,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                            FILE_FLAG_OVERLAPPED, NULL);
            printf("  PIPE%02d open: %s", i, p == INVALID_HANDLE_VALUE ? "FAILED" : "ok");
            if (p == INVALID_HANDLE_VALUE)
                printf(" (%lu)", GetLastError());
            printf("\n");
            if (p != INVALID_HANDLE_VALUE)
                CloseHandle(p);
            if (doRead && in && (eps[i].Attributes & 3) == 2)
                TryRead(pipePath, &eps[i]);
        }
        free(det);
    }
    SetupDiDestroyDeviceInfoList(set);

    if (!found)
        printf("\nNo UsbStreamDriver interfaces present. Plug in the glasses and check Device Manager.\n");
    return found ? 0 : 2;
}
