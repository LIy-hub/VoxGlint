"""Portable compile/run and source guard for the actual terrain lease book.

The test compiles the actual production header using an instrumented minimal
UE container adapter. It does not run the real UE/Fabric network, mapping,
decoder, or producer lease completion.
"""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "ue-renderer/Source/MinecraftUEViewer/Private"
CORE = r"""
#pragma once
#include <algorithm>
#include <cassert>
#include <cstdint>
#define DO_GUARD_SLOW 1
#define checkSlow(X) assert(X)
#include <vector>
using uint64 = uint64_t;
using int32 = int32_t;
enum class EAllowShrinking { No };
struct FMath {
    static int32 Min(int32 A, int32 B) { return std::min(A,B); }
};
template<class T> class TArray {
    std::vector<T> Values;
public:
    void Add(T Value) { Values.push_back(Value); }
    bool IsEmpty() const { return Values.empty(); }
    int32 Num() const { return int32(Values.size()); }
    T operator[](int32 i) const { return Values.at(i); }
    void RemoveAt(int32 Start, int32 Count, EAllowShrinking) {
        assert(Start>=0 && Count>=0 && Start+Count<=Num());
        Values.erase(Values.begin()+Start, Values.begin()+Start+Count);
    }
    void Reset() { Values.clear(); }
};
"""
HARNESS = r"""
#include "BridgeTerrainLeaseBook.h"
#include <array>
#include <limits>
#include <random>
#include <string>

struct Old {
    uint64 Last = 0;
    std::vector<uint64> Pending;
    int32 Encoded = 0;
    bool IsNewToken(uint64 Token) const { return Token>Last; }
    void RecordAcceptedToken(uint64 Token) { Last=Token; }
    void QueueRelease(uint64 Token) { Pending.push_back(Token); }
    bool HasPendingReleases() const { return !Pending.empty(); }
    int32 StartEncodedPrefix(int32 Limit) {
        Encoded=std::min(Limit,int32(Pending.size()));
        return Encoded;
    }
    uint64 EncodedToken(int32 Index) const { return Pending.at(Index); }
    bool BindEncodedFrame(int32) { return true; }
    bool FinishEncodedPrefix(int32, int32) {
        if(Encoded>0) {
            Pending.erase(Pending.begin(),Pending.begin()+Encoded);
            Encoded=0;
        }
        return true;
    }
    void AbandonEncodedPrefix() { Encoded=0; }
    void ResetAdmission() { Last=0; }
    void DiscardPendingReleases() { Pending.clear(); Encoded=0; }
};

template<class B>
std::vector<uint8_t> Encode(B& Book, int32 Maximum) {
    const auto N=Book.StartEncodedPrefix(Maximum);
    std::vector<uint8_t> Result{uint8_t(N)};
    for(int32 i=0;i<N;i++) {
        uint64 token=Book.EncodedToken(i);
        for(int j=7;j>=0;j--) Result.push_back(uint8_t(token>>(j*8)));
    }
    assert(Book.BindEncodedFrame(100+8*N));
    return Result;
}
int main(int argc, char** argv) {
    FBridgeTerrainLeaseBook Book;
    if(argc>1) {
        std::string Mode(argv[1]);
        if(Mode=="regress") {
            Book.RecordAcceptedToken(2); Book.RecordAcceptedToken(1);
        } else if(Mode=="negative") {
            assert(Book.StartEncodedPrefix(-1)==-1);
        } else if(Mode=="resnapshot") {
            // Even zero release count must not allow a pending Input
            // to be resnapshotted (new releases append only).
            assert(Book.StartEncodedPrefix(32)==0);
            Book.QueueRelease(8);
            assert(Book.StartEncodedPrefix(32)==-1);
            assert(Book.BindEncodedFrame(100));
            assert(!Book.BindEncodedFrame(108));
            assert(!Book.FinishEncodedPrefix(99,100));
            assert(Book.FinishEncodedPrefix(100,100));
            assert(Book.HasPendingReleases());
        } else if(Mode=="tail") {
            Book.QueueRelease(9); Book.QueueRelease(8);
            Book.StartEncodedPrefix(1); Book.EncodedToken(1);
        }
        return 0;
    }
    assert(!Book.IsNewToken(0));
    assert(Book.IsNewToken(1));
    Book.RecordAcceptedToken(11);
    assert(!Book.IsNewToken(11)&&!Book.IsNewToken(10)&&Book.IsNewToken(12));
    Book.RecordAcceptedToken(std::numeric_limits<uint64>::max());
    assert(!Book.IsNewToken(std::numeric_limits<uint64>::max()));
    assert(!Book.HasPendingReleases());
    // No scene reset call: same-connection token monotonicity persists.
    Book.QueueRelease(0x0102030405060708ull);
    Book.QueueRelease(0x1112131415161718ull);
    auto Bytes=Encode(Book,1);
    assert((Bytes==std::vector<uint8_t>{1,1,2,3,4,5,6,7,8}));
    // New releases arriving while an Input send is partially complete must
    // not modify the encoded prefix or remove it early.
    Book.QueueRelease(0xfedcba9876543210ull);
    assert(Book.EncodedToken(0)==0x0102030405060708ull);
    assert(Book.HasPendingReleases());
    assert(!Book.FinishEncodedPrefix(107,108)); // partial write
    assert(!Book.FinishEncodedPrefix(109,108)); // impossible over-write
    assert(!Book.FinishEncodedPrefix(100,100)); // wrong frame size
    assert(Book.FinishEncodedPrefix(108,108));
    Bytes=Encode(Book,2);
    assert((Bytes==std::vector<uint8_t>{2,0x11,0x12,0x13,0x14,0x15,0x16,0x17,0x18,
        0xfe,0xdc,0xba,0x98,0x76,0x54,0x32,0x10}));
    assert(Book.FinishEncodedPrefix(116,116));
    assert(!Book.HasPendingReleases());
    assert(!Book.FinishEncodedPrefix(116,116)); // duplicate receipt
    // StopControl can abandon an unsent frame with either an empty
    // or nonempty release prefix. Never consume that pending queue.
    assert(Encode(Book,32)==std::vector<uint8_t>{0});
    Book.QueueRelease(7);
    Book.AbandonEncodedPrefix();
    assert(Encode(Book,32).size()==9 && Book.EncodedToken(0)==7);
    Book.QueueRelease(9);
    Book.AbandonEncodedPrefix();
    assert(Encode(Book,32).size()==17 && Book.EncodedToken(0)==7 && Book.EncodedToken(1)==9);
    assert(Book.FinishEncodedPrefix(116,116));
    assert(!Book.HasPendingReleases());
    Book.QueueRelease(1);
    assert(Encode(Book,6).size()==9);
    // Preserve original separation of admission reset and release discard.
    Book.ResetAdmission();
    assert(Book.IsNewToken(1)&&!Book.IsNewToken(0)&&Book.HasPendingReleases());
    Book.DiscardPendingReleases();
    assert(!Book.HasPendingReleases());
    assert(!Book.FinishEncodedPrefix(108,108));
    // Match old state transitions across deterministic repeated partial
    // writes, append-before-completion, discarded frames, cap and reconnect.
    Old OldBook;
    std::mt19937_64 rng(0x5ec710);
    bool PendingFrame=false;
    int32 FrameBytes=0;
    for(int step=0;step<20000;step++) {
        uint64 Token=rng();
        switch(rng()%8) {
        case 0:
            assert(Book.IsNewToken(Token)==OldBook.IsNewToken(Token));
            if(Book.IsNewToken(Token)) {
                Book.RecordAcceptedToken(Token); OldBook.RecordAcceptedToken(Token);
            }
            break;
        case 1:
            Book.QueueRelease(Token); OldBook.QueueRelease(Token); break;
        case 2:
            if(!PendingFrame) {
                int cap=int(rng()%40);
                const auto Encoded=Encode(Book,cap);
                assert(Encoded==Encode(OldBook,cap));
                FrameBytes=100+8*Encoded[0];
                PendingFrame=true;
            }
            break;
        case 3:
            if(PendingFrame) {
                assert(Book.FinishEncodedPrefix(FrameBytes,FrameBytes));
                OldBook.FinishEncodedPrefix(FrameBytes,FrameBytes);
                PendingFrame=false;
            }
            break;
        case 4: // wouldblock/partial write: no state change
            if(PendingFrame) assert(!Book.FinishEncodedPrefix(FrameBytes-1,FrameBytes));
            break;
        case 5:
            Book.ResetAdmission(); OldBook.ResetAdmission();
            Book.DiscardPendingReleases(); OldBook.DiscardPendingReleases();
            PendingFrame=false; break;
        case 6:
            assert(Book.IsNewToken(1)==OldBook.IsNewToken(1)); break;
        case 7:
            if(PendingFrame) {
                Book.AbandonEncodedPrefix(); OldBook.AbandonEncodedPrefix();
                PendingFrame=false;
            }
            break;
        }
        assert(Book.HasPendingReleases()==OldBook.HasPendingReleases());
    }
}
"""


def function(text, name):
    match = re.search(r"\bABridgeViewer::" + re.escape(name) + r"\(", text)
    if not match:
        raise AssertionError(name)
    start = text.index("{", match.start())
    depth = 0
    for end in range(start, len(text)):
        if text[end] == "{":
            depth += 1
        elif text[end] == "}":
            depth -= 1
            if depth == 0:
                return text[start:end+1]
    raise AssertionError(name)


class TerrainLeaseBookTests(unittest.TestCase):
    def setUp(self):
        self.header = (SOURCE / "BridgeViewer.h").read_text(encoding="utf8")
        self.viewer = (SOURCE / "BridgeViewer.cpp").read_text(encoding="utf8")
        self.input = (SOURCE / "BridgeViewerInput.cpp").read_text(encoding="utf8")
        self.mesher = (SOURCE / "BridgeMesher.cpp").read_text(encoding="utf8")

    def assert_order(self, text, anchors):
        cursor = 0
        for item in anchors:
            cursor = text.index(item, cursor)+len(item)

    def test_private_book_owns_fields(self):
        for text in (self.header,self.viewer,self.input,self.mesher):
            self.assertNotRegex(text,r"\b(?:LastTerrainToken|TerrainReleases)\b")
        self.assertNotIn("EncodedTerrainReleaseCount",self.header)
        self.assertIn("FBridgeTerrainLeaseBook TerrainLeaseBook;",self.header)

    def test_only_validated_descriptor_advances_token(self):
        self.assert_order(function(self.mesher,"ApplyTerrainShm"),[
            "Descriptor.U32() != SceneState.Serial()",
            "TerrainLeaseBook.IsNewToken(Token)",
            "TerrainShm.Resolve(Offset, BodyBytes)",
            "FReader Lights{Data + MeshBytes}",
            "Lights.U32() != SceneState.Serial()",
            "TerrainLeaseBook.RecordAcceptedToken(Token)",
            "ReleaseTerrainLease(Token)"])
        self.assertEqual(self.mesher.count("TerrainLeaseBook.RecordAcceptedToken(Token)"),1)

    def test_release_admission_only_live_client(self):
        self.assert_order(function(self.mesher,"ReleaseTerrainLease"),[
            "if (SessionSockets.HasClient())", "TerrainLeaseBook.QueueRelease(Token)"])

    def test_send_prefix_only_after_full_frame(self):
        self.assert_order(function(self.input,"FlushInput"),[
            "if (!InputState.IsPending())","InputState.NeedsFrame([this]() { return TerrainLeaseBook.HasPendingReleases(); }, Now)","EncodeInput(Now)",
            "SendClient(InputState.GetCurrentData()","return Error == SE_EWOULDBLOCK",
            "if (!InputState.Advance(Sent))","return true;",
            "RecordCandidateSent()","TerrainLeaseBook.FinishEncodedPrefix(InputState.GetOffset(), InputState.GetSize())","InputState.CompleteFrame()"])
        self.assertEqual(self.input.count("TerrainLeaseBook.FinishEncodedPrefix("),1)

    def test_abandon_only_on_existing_unsent_discard_and_close(self):
        self.assert_order(function(self.input,"StopControl"),[
            "if (InputState.CanAbandonUnsent())",
            "HudState.RestoreUnsentRelease(InputState.GetEncodedReleaseMask())", "TerrainLeaseBook.AbandonEncodedPrefix()",
            "InputState.AbandonUnsent()"])
        self.assert_order(function(self.input,"CloseMinecraft"),[
            "InputState.GetOffset() + Sent != InputState.GetSize()", "return;",
            "RecordCandidateSent()", "InputState.ResetOffset();",
            "TerrainLeaseBook.AbandonEncodedPrefix()", "InputState.ClearPending()",
            "SendClient(CloseFrame"])
        self.assertEqual(self.input.count("TerrainLeaseBook.AbandonEncodedPrefix();"),2)
        self.assertNotIn("FinishEncodedPrefix",function(self.input,"CloseMinecraft"))
        self.assertNotIn("FinishEncodedPrefix",function(self.input,"StopControl"))

    def test_wire_serialization_unchanged(self):
        owner = (SOURCE / "BridgeInputState.h").read_text(encoding="utf8")
        self.assert_order(owner, ["void Encode(", "Codec::InputBaseSize+Codec::InputEventSize*EventCount+8*TerrainReleaseCount", "Prefix(Bytes.data())", "Cursor+=Codec::InputEventSize", "Tokens(Cursor)", "Queue.RemovePrefix(EventCount)"])
        self.assertIn("return bPending&&Offset==0;",owner)
        self.assertIn("Offset+=Sent;return Offset>=Size;",owner)
        self.assert_order(function(self.input,"EncodeInput"),[
            "TerrainLeaseBook.StartEncodedPrefix(MaxTerrainReleases)",
            "InputState.Encode(EventCount, EncodedTerrainReleaseCount,",
            "FrameBytes[68] = uint8(EncodedTerrainReleaseCount)",
            "Index < EncodedTerrainReleaseCount","TerrainLeaseBook.EncodedToken(Index)",
            "WriteBigEndian(Cursor, uint32(Token >> 32))",
            "WriteBigEndian(Cursor + 4, uint32(Token))","Cursor += 8",
            "TerrainLeaseBook.BindEncodedFrame(InputState.GetSize())","InputState.FinishEncoded(Now)"])

    def test_disconnect_and_scene_clear(self):
        self.assert_order(function(self.viewer,"Disconnect"),[
            "SessionSockets.CloseClient()","TerrainLeaseBook.ResetAdmission()","TerrainShm.Unmap()",
            "ClearTerrain(Transition)","TerrainLeaseBook.DiscardPendingReleases()"])
        self.assertNotIn("TerrainLeaseBook.ResetAdmission",function(self.viewer,"ClearTerrain"))
        self.assertNotIn("TerrainLeaseBook.DiscardPendingReleases",function(self.viewer,"ClearTerrain"))

    def test_actual_header_compiled_against_old_reference(self):
        compiler=os.environ.get("CXX") or shutil.which("c++") or shutil.which("g++") or shutil.which("clang++")
        if not compiler:
            self.skipTest("No portable C++ compiler")
        with tempfile.TemporaryDirectory(prefix="vox-terrain-lease-") as temp:
            d=Path(temp)
            shutil.copyfile(SOURCE/"BridgeTerrainLeaseBook.h",d/"BridgeTerrainLeaseBook.h")
            (d/"CoreMinimal.h").write_text(CORE,encoding="utf8")
            (d/"harness.cpp").write_text(HARNESS,encoding="utf8")
            build=subprocess.run([compiler,"-std=c++17","-Wall","-Wextra","-Werror",str(d/"harness.cpp"),
                                  "-o",str(d/"harness")],capture_output=True,text=True,timeout=30)
            self.assertEqual(build.returncode,0,build.stdout+build.stderr)
            run=subprocess.run([str(d/"harness")],capture_output=True,text=True,timeout=10)
            self.assertEqual(run.returncode,0,run.stdout+run.stderr)
            for mode in ("regress","tail"):
                bad=subprocess.run([str(d/"harness"),mode],cwd=d,capture_output=True,text=True,timeout=10)
                self.assertNotEqual(bad.returncode,0,mode+" violated checked caller invariant")
            for mode in ("negative","resnapshot"):
                safe=subprocess.run([str(d/"harness"),mode],cwd=d,capture_output=True,text=True,timeout=10)
                self.assertEqual(safe.returncode,0,mode+safe.stdout+safe.stderr)


if __name__ == "__main__":
    unittest.main()
