// The link's records (include/winzee/ipc.h), as either side reads them: a
// record shorter or longer than the reader knows, a WM_COPYDATA that is not
// one of ours, and the handles and coordinates the records carry.

#include "dil/test/dil_test.h"

#include "winzee/ipc.h"

#include <cstddef>
#include <cstring>
#include <vector>

using namespace wz;

namespace {

// A WM_COPYDATA as IpcSend makes it: the header, then the body.
struct Packet
{
    std::vector<BYTE> bytes;
    COPYDATASTRUCT    cds{};

    Packet(IpcKind kind, const void* body, uint32_t size, uint16_t version = kIpcVersion,
           ULONG_PTR magic = kIpcMagic)
    {
        IpcHeader h;
        h.version = version;
        h.kind    = static_cast<uint16_t>(kind);
        h.seq     = 7;
        bytes.resize(sizeof h + size);
        memcpy(bytes.data(), &h, sizeof h);
        if (size)
            memcpy(bytes.data() + sizeof h, body, size);
        cds.dwData = magic;
        cds.cbData = static_cast<DWORD>(bytes.size());
        cds.lpData = bytes.data();
    }
    LPARAM lp() { return reinterpret_cast<LPARAM>(&cds); }
};

} // namespace

DIL_TEST(Ipc, a_record_reads_back_as_sent)
{
    IpcBarsUp up;
    up.bars = 3;
    Packet      p(IpcKind::BarsUp, &up, sizeof up);
    IpcHeader   h;
    const BYTE* body = nullptr;
    uint32_t    size = 0;
    VERIFY(IpcRead(p.lp(), h, body, size));
    COMPARE((int)h.kind, (int)IpcKind::BarsUp);
    COMPARE(h.seq, 7u);
    COMPARE(size, (uint32_t)sizeof up);
    COMPARE(IpcBody<IpcBarsUp>(body, size).bars, 3u);
}

DIL_TEST(Ipc, what_is_not_ours_is_refused)
{
    IpcBarsUp   up;
    IpcHeader   h;
    const BYTE* body = nullptr;
    uint32_t    size = 0;
    // Another program's WM_COPYDATA (its own dwData).
    Packet other(IpcKind::BarsUp, &up, sizeof up, kIpcVersion, 0x1234);
    VERIFY(!IpcRead(other.lp(), h, body, size));
    // Another version of the link.
    Packet newer(IpcKind::BarsUp, &up, sizeof up, kIpcVersion + 1);
    VERIFY(!IpcRead(newer.lp(), h, body, size));
    // Shorter than a header.
    Packet cut(IpcKind::BarsUp, nullptr, 0);
    cut.cds.cbData = sizeof(IpcHeader) - 1;
    VERIFY(!IpcRead(cut.lp(), h, body, size));
    // No data at all.
    VERIFY(!IpcRead(0, h, body, size));
}

DIL_TEST(Ipc, a_shorter_record_fills_what_is_missing_with_zeros)
{
    // An older shell's FlyoutEdge: the edge alone, no ownCalendar after it.
    const uint32_t edge = 1;
    const auto     fe   = IpcBody<IpcFlyoutEdge>(reinterpret_cast<const BYTE*>(&edge), sizeof edge);
    COMPARE(fe.edge, 1u);
    COMPARE(fe.ownCalendar, 0u);
    // Nothing at all: every field zero (not the record's own defaults).
    const BYTE nothing = 0;
    const auto none    = IpcBody<IpcFlyoutEdge>(&nothing, 0);
    COMPARE(none.edge, 0u);
}

DIL_TEST(Ipc, a_longer_record_is_read_as_far_as_it_is_known)
{
    // A newer sender's Welcome, grown at its end.
    struct Grown
    {
        IpcWelcome known;
        uint32_t   later[4];
    } g{};
    g.known.pid         = 42;
    g.known.networkIcon = 1;
    g.later[0]          = 0xFFFFFFFF;
    const auto w = IpcBody<IpcWelcome>(reinterpret_cast<const BYTE*>(&g), sizeof g);
    COMPARE(w.pid, 42u);
    COMPARE(w.networkIcon, 1u);
}

DIL_TEST(Ipc, a_window_handle_survives_the_record)
{
    // Only a handle's low 32 bits mean anything; back to a HWND they are
    // sign-extended, as Windows hands them out.
    const HWND low = reinterpret_cast<HWND>(static_cast<intptr_t>(0x000A0B0C));
    VERIFY(IpcHwnd(IpcHwnd(low)) == low);
    const HWND high = reinterpret_cast<HWND>(static_cast<intptr_t>(static_cast<int32_t>(0x800A0B0C)));
    VERIFY(IpcHwnd(IpcHwnd(high)) == high);
    COMPARE(IpcHwnd(static_cast<HWND>(nullptr)), 0u);
}

DIL_TEST(Ipc, a_coordinate_stays_within_sixteen_bits)
{
    COMPARE((int)IpcCoord(0), 0);
    COMPARE((int)IpcCoord(-1920), -1920);
    COMPARE((int)IpcCoord(32767), 32767);
    // Past them: held at the edge, not wrapped round to the far side.
    COMPARE((int)IpcCoord(40000), 32767);
    COMPARE((int)IpcCoord(-40000), -32768);
}

DIL_TEST(Ipc, the_tables_carry_only_the_rows_in_use)
{
    // What link.cpp sends of a table: the count and that many rects.
    IpcTaskRects t;
    t.count         = 2;
    t.rects[0].hwnd = 11;
    t.rects[1].hwnd = 22;
    const uint32_t size = (uint32_t)(offsetof(IpcTaskRects, rects) + t.count * sizeof(IpcTaskRect));
    VERIFY(size < sizeof t);
    const auto back = IpcBody<IpcTaskRects>(reinterpret_cast<const BYTE*>(&t), size);
    COMPARE(back.count, 2u);
    COMPARE(back.rects[1].hwnd, 22u);
    COMPARE(back.rects[2].hwnd, 0u);
    // ...and every table fits a record.
    VERIFY(sizeof(IpcTaskRects) <= kIpcMaxBody);
    VERIFY(sizeof(IpcTrayRects) <= kIpcMaxBody);
}
