"""Actual atlas IO ownership code compiled with controlled async/file adapters."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]
SOURCE=ROOT/"ue-renderer/Source/MinecraftUEViewer/Private"
CORE=r"""
#pragma once
#include <cassert>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#define checkSlow(X) assert(X)
using uint32=uint32_t;
using uint8=uint8_t;
using FString=std::string;
template<class T> using TArray=std::vector<T>;
template<class T> auto MoveTemp(T& t) { return std::move(t); }
template<class T> class TUniquePtr {
    std::unique_ptr<T> P;
public:
    TUniquePtr()=default;
    explicit TUniquePtr(std::unique_ptr<T> In):P(std::move(In)){}
    TUniquePtr(TUniquePtr&&)=default;
    TUniquePtr& operator=(TUniquePtr&&)=default;
    T* Get() const { return P.get(); }
    void Reset() { P.reset(); }
    explicit operator bool() const { return bool(P); }
};
template<class T,class... Args> auto MakeUnique(Args&&... a) {
    return TUniquePtr<T>(std::make_unique<T>(std::forward<Args>(a)...));
}
enum class ESPMode { ThreadSafe };
template<class T,ESPMode M> class TSharedPtr {
    std::shared_ptr<T> P;
public:
    TSharedPtr()=default;
    explicit TSharedPtr(std::shared_ptr<T> In):P(std::move(In)){}
    T& operator*() const { return *P; }
    void Reset() { P.reset(); }
    explicit operator bool() const { return bool(P); }
};
template<class T,ESPMode M,class... Args> auto MakeShared(Args&&... a) {
    return TSharedPtr<T,M>(std::make_shared<T>(std::forward<Args>(a)...));
}
struct FThreadSafeBool {
    bool V;
    explicit FThreadSafeBool(bool In):V(In){}
    explicit operator bool()const{return V;}
    void operator=(bool In){V=In;}
};
template<class T> class TOptional {
    std::optional<T> V;
public:
    TOptional()=default;
    TOptional& operator=(T In){V=std::move(In);return *this;}
    T& operator*(){return *V;}
    void Reset(){V.reset();}
    explicit operator bool()const{return bool(V);}
};
inline std::vector<std::string> Events;
inline void Event(std::string Value){Events.push_back(std::move(Value));}
"""
FUTURE=r"""
#pragma once
#include "CoreMinimal.h"
template<class T> class TFuture {
public:
    struct State { std::optional<T> Result; };
    std::shared_ptr<State> S;
    TFuture()=default;
    explicit TFuture(std::shared_ptr<State> In):S(std::move(In)){}
    bool IsValid()const{return bool(S);}
    bool IsReady()const{return S&&S->Result.has_value();}
    T Consume(){assert(IsReady());Event("consume");return std::move(*S->Result);}
};
"""
ASYNC=r"""
#pragma once
#include "Async/Future.h"
enum class EAsyncExecution { ThreadPool };
inline std::vector<std::function<void()>> PendingJobs;
template<class Callable> auto Async(EAsyncExecution,Callable Job){
    using T=decltype(Job());
    auto State=std::make_shared<typename TFuture<T>::State>();
    Event("submit");
    PendingJobs.emplace_back([State,Job=std::move(Job)]() mutable {
        State->Result.emplace(Job());
        Event("worker_complete");
    });
    return TFuture<T>(std::move(State));
}
inline void RunOne(){
    assert(!PendingJobs.empty());
    auto F=std::move(PendingJobs.front());
    PendingJobs.erase(PendingJobs.begin());
    F();
}
"""
CACHE=r"""
#pragma once
#include "CoreMinimal.h"
struct FBridgeAtlasFile {
    std::string Name;
    explicit FBridgeAtlasFile(std::string In):Name(std::move(In)){Event("open:"+Name);}
    ~FBridgeAtlasFile(){Event("close:"+Name);}
};
namespace BridgeAtlasCache {
inline bool IgnoreCancellation=false;
inline bool Fail=false;
inline TUniquePtr<FBridgeAtlasFile> LoadAtlasFile(const FString& Root,const FString& Key,
    const TArray<uint8>& Reference,const FThreadSafeBool& Cancelled)
{
    assert(Root=="root:"+Key);
    assert(Reference==TArray<uint8>{uint8(Key.at(0))});
    const bool WasCancelled=bool(Cancelled);
    Event(std::string("read:")+Key+(WasCancelled?":cancelled":":current"));
    if(Fail||(WasCancelled&&!IgnoreCancellation)) return {};
    return MakeUnique<FBridgeAtlasFile>(Key);
}
}
"""
HARNESS=r"""
#include "BridgeAtlasReadOwner.h"
#include "Async/Async.h"
using Owner=FBridgeAtlasReadOwner;
using Result=Owner::EPollResult;

void Expect(std::initializer_list<std::string> V) {
    assert(Events==std::vector<std::string>(V));
    Events.clear();
}
void Offer(Owner& O,uint32 Scene,const std::string& Key) {
    assert(O.BeginOffer(Scene,"root:"+Key,Key,{uint8(Key.at(0))}));
}
Result Poll(Owner& O,uint32 Scene,bool Eligible) {
    return O.Poll(Scene,[Eligible](){Event("eligible");return Eligible;},
        [](Result R){Event(R==Result::Restarted?"notify:preparing":"notify:rejected");});
}
int main(){
    {
        Owner O;
        assert(!O.GetPrepared(1));
        assert(Poll(O,1,true)==Result::NoChange);
        Expect({});
        Offer(O,1,"a");
        Expect({"submit"});
        assert(Poll(O,1,true)==Result::NoChange);
        Expect({});
        RunOne();
        Expect({"read:a:current","open:a","worker_complete"});
        assert(Poll(O,1,true)==Result::NoChange);
        Expect({"consume"});
        assert(O.GetPrepared(1)&&O.GetPrepared(1)->Name=="a");
        O.ClosePrepared(); O.ClosePrepared();
        Expect({"close:a"});
        assert(!O.GetPrepared(1));
        // Failure reports Rejected and does not retain a file.
        BridgeAtlasCache::Fail=true;
        Offer(O,2,"b"); RunOne();
        Expect({"submit","read:b:current","worker_complete"});
        assert(Poll(O,2,true)==Result::Rejected);
        Expect({"consume","notify:rejected"});
        assert(!O.GetPrepared(2)); BridgeAtlasCache::Fail=false;

        // First generation finishes after invalidation and ignores its flag.
        // It must be consumed and closed, never adopted. New generation
        // waits for old completion, and only newest pending offer is started.
        BridgeAtlasCache::IgnoreCancellation=true;
        Offer(O,3,"c"); O.Invalidate(); Offer(O,4,"d"); Offer(O,4,"e");
        assert(PendingJobs.size()==1);
        Expect({"submit"});
        assert(Poll(O,4,true)==Result::NoChange);
        Expect({});
        RunOne();
        Expect({"read:c:cancelled","open:c","worker_complete"});
        assert(Poll(O,4,true)==Result::Restarted);
        // Original notification precedes stale local handle destruction.
        Expect({"consume","eligible","submit","notify:preparing","close:c"});
        assert(PendingJobs.size()==1&&!O.GetPrepared(4));
        RunOne(); Expect({"read:e:current","open:e","worker_complete"});
        assert(Poll(O,4,true)==Result::NoChange);
        Expect({"consume"});
        assert(O.GetPrepared(4)&&O.GetPrepared(4)->Name=="e");
        O.Invalidate(); Expect({"close:e"});

        // Pending generation mismatch must not evaluate eligibility or launch.
        Offer(O,5,"f"); O.Invalidate(); Offer(O,6,"g"); RunOne();
        Expect({"submit","read:f:cancelled","open:f","worker_complete"});
        assert(Poll(O,7,true)==Result::NoChange);
        Expect({"consume","close:f"});
        assert(PendingJobs.empty()&&!O.GetPrepared(7));

        // Pending scene matches but caller now has texture/use-disk guard.
        Offer(O,8,"h"); O.Invalidate(); Offer(O,8,"i"); RunOne();
        Expect({"submit","read:h:cancelled","open:h","worker_complete"});
        assert(Poll(O,8,false)==Result::NoChange);
        Expect({"consume","eligible","close:h"});
        assert(PendingJobs.empty()&&!O.GetPrepared(8));

        // An active cancelled read may already have received a native handle
        // before the cancel; subsequent invalidation must still close it.
        Offer(O,9,"j"); RunOne(); O.Invalidate();
        Expect({"submit","read:j:current","open:j","worker_complete"});
        assert(Poll(O,9,true)==Result::NoChange);
        Expect({"consume","close:j"});
        assert(!O.GetPrepared(9));

        // A concurrent pending offer cancelled before completion never starts.
        Offer(O,10,"k"); Offer(O,10,"l"); O.Invalidate(); RunOne();
        Expect({"submit","read:k:cancelled","open:k","worker_complete"});
        assert(Poll(O,10,true)==Result::NoChange);
        Expect({"consume","close:k"});
        assert(PendingJobs.empty()&&!O.GetPrepared(10));
        // A completed result from a superseded same-wire-scene offer cannot
        // inherit its replacement's receipt even if cancellation was absent.
        Offer(O,12,"n"); Offer(O,12,"o"); RunOne();
        Expect({"submit","read:n:current","open:n","worker_complete"});
        assert(Poll(O,12,false)==Result::NoChange);
        Expect({"consume","eligible","close:n"});
        assert(!O.GetPrepared(12)&&PendingJobs.empty());

        // Wrong scene cannot publish even without a cancel hint; this is the
        // owner-local identity backstop, not a new valid-path policy.
        Offer(O,13,"p"); RunOne();
        Expect({"submit","read:p:current","open:p","worker_complete"});
        assert(Poll(O,14,true)==Result::NoChange);
        Expect({"consume","close:p"});
        assert(!O.GetPrepared(14));

        // A previously prepared result is readable only through the exact
        // live ticket, and invalidated same serial cannot recover it.
        Offer(O,15,"q"); RunOne();
        Expect({"submit","read:q:current","open:q","worker_complete"});
        assert(Poll(O,15,true)==Result::NoChange);
        Expect({"consume"});
        assert(O.GetPrepared(15)&&!O.GetPrepared(16));
        O.Invalidate(); Expect({"close:q"});
        Offer(O,15,"r"); RunOne();
        Expect({"submit","read:r:current","open:r","worker_complete"});
        assert(Poll(O,15,true)==Result::NoChange);
        Expect({"consume"});
        assert(O.GetPrepared(15)&&O.GetPrepared(15)->Name=="r");
        O.ClosePrepared(); Expect({"close:r"});
        BridgeAtlasCache::IgnoreCancellation=false;
    }
    Expect({});
    // Exactly the existing fallback destructor semantics: no explicit wait,
    // worker inputs and shared cancellation outlive the owner.
    {
        Owner O;
        Offer(O,11,"m");
        Expect({"submit"});
    }
    RunOne();
    Expect({"read:m:current","open:m","worker_complete","close:m"});
}
"""


class AtlasReadOwnerTests(unittest.TestCase):
    def test_actual_owner_compiled_with_controlled_async(self):
        compiler=os.environ.get("CXX") or shutil.which("c++") or shutil.which("g++") or shutil.which("clang++")
        if not compiler:
            self.skipTest("No portable C++ compiler")
        with tempfile.TemporaryDirectory(prefix="vox-atlas-owner-") as temp:
            d=Path(temp)
            for name in ("BridgeAtlasReadOwner.cpp","BridgeAtlasReadOwner.h","BridgeAtlasReadTicket.h"):
                shutil.copyfile(SOURCE/name,d/name)
            (d/"Async").mkdir();(d/"Templates").mkdir()
            for name,data in {"CoreMinimal.h":CORE,
                "Async/Future.h":FUTURE,"Async/Async.h":ASYNC,
                "Templates/Function.h":'#pragma once\n#include "CoreMinimal.h"\ntemplate<class F> using TFunctionRef=std::function<F>;\n',
                "BridgeAtlasCache.h":CACHE,"harness.cpp":HARNESS}.items():
                (d/name).write_text(data,encoding="utf8")
            cmd=[compiler,"-std=c++17","-Wall","-Wextra","-Werror","-I",str(d),
                 str(d/"BridgeAtlasReadOwner.cpp"),str(d/"harness.cpp"),"-o",str(d/"harness")]
            build=subprocess.run(cmd,capture_output=True,text=True,timeout=30)
            self.assertEqual(build.returncode,0,build.stdout+build.stderr)
            run=subprocess.run([str(d/"harness")],capture_output=True,text=True,timeout=15)
            self.assertEqual(run.returncode,0,run.stdout+run.stderr)

    def test_no_raw_viewer_owner_and_guarded_cancellation(self):
        header=(SOURCE/"BridgeViewer.h").read_text()
        cache=(SOURCE/"BridgeAtlasCache.cpp").read_text()
        mesher=(SOURCE/"BridgeMesher.cpp").read_text()
        for text in (header,cache,mesher):
            self.assertNotRegex(text,r"\b(?:AtlasReadCancelled|AtlasRead|PreparedAtlasFile|PendingAtlasOffer|FPendingAtlasOffer)\b")
        for name in ("BridgeAtlasReadOwner.cpp","BridgeAtlasReadOwner.h","BridgeAtlasReadTicket.h"):
            contents=(SOURCE/name).read_text()
            self.assertNotRegex(contents,r"\b(?:ABridgeViewer|UTexture2D)\b")
        self.assertIn("FBridgeAtlasReadOwner AtlasReadOwner;",header)
        self.assertIn("AtlasReadOwner.Invalidate();\n    AtlasAssets.ClearOfferIdentity();",cache)
        self.assertIn("AtlasReadOwner.Invalidate();\n        ReleaseReusableTerrainAtlases();",mesher)
        self.assertIn("if (AtlasReadOwner.BeginOffer(SceneState.Serial(), MoveTemp(Root), Key, MoveTemp(Reference)))\n        {\n            SetAtlasReply(EAtlasCacheStatus::Preparing);",cache)
        self.assertIn("AtlasReadOwner.ClosePrepared();\n        SetAtlasReply(EAtlasCacheStatus::Ready);",cache)

if __name__=="__main__":
    unittest.main()
