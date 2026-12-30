"""Portable owner/dispatch contract for the actual BridgeRasterGroup.cpp.

The test copies the production group source verbatim and compiles it against
instrumented pass and UE-type stubs. It does not compile the real UE passes,
execute RHI commands or certify runtime rendering. Missing C++ compiler skips
only the native-independent compile/run test explicitly.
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
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>
#include <string>
#include <cassert>
#define checkSlow(X) assert(X)
using uint32 = std::uint32_t;
constexpr uint32 MAX_uint32 = UINT32_MAX;
struct FIntVector { int X,Y,Z; };
struct FIntPoint { int X,Y; };
class UWorld {};
template<class T> struct TConstArrayView {
    const T* Data = nullptr;
    int Num = 0;
};
template<class T> class TUniquePtr {
    std::unique_ptr<T> P;
public:
    TUniquePtr() = default;
    TUniquePtr(TUniquePtr&&) = default;
    TUniquePtr& operator=(TUniquePtr&&) = default;
    ~TUniquePtr() = default;
    explicit TUniquePtr(std::unique_ptr<T> V) : P(std::move(V)) {}
    void Reset() { P.reset(); }
    explicit operator bool() const { return bool(P); }
    bool IsValid() const { return bool(P); }
    T* operator->() const { return P.get(); }
};
template<class T, class... A> auto MakeUnique(A&&... Arg) {
    return TUniquePtr<T>(std::make_unique<T>(std::forward<A>(Arg)...));
}
template<class T> class TSharedPtr {
    std::shared_ptr<T> P;
public:
    TSharedPtr() = default;
    explicit TSharedPtr(std::shared_ptr<T> V) : P(std::move(V)) {}
    void Reset() { P.reset(); }
    bool IsValid() const { return bool(P); }
    std::shared_ptr<T> ToSharedRef() const { assert(P); return P; }
};
template<class T, class... A> auto MakeShared(A&&... Arg) {
    return TSharedPtr<T>(std::make_shared<T>(std::forward<A>(Arg)...));
}
inline std::vector<std::string> Calls;
inline void Call(const std::string& Value) { Calls.push_back(Value); }
"""
COMMON = r"""
#pragma once
#include "CoreMinimal.h"
namespace BridgeRaster {
struct FFrameContext { uint32 FrameCounter; };
struct FSharedRenderState {
    FSharedRenderState() { Call("shared:init"); }
    ~FSharedRenderState() { Call("shared:destroy"); }
};
}
"""
WIRE = '#pragma once\nnamespace BridgeWire { struct FSectionLight { int ID; }; }\n'
GLASS = '#pragma once\nstruct FBridgeGlassLighting { struct FSectionGlassVolume { int ID; }; };\n'
FLOODFILL_EXTRA = r"""
    void CommitSection(const FIntVector& Section, const McTerrain::FSectionVoxelOpacity* Opacity,
        TConstArrayView<BridgeWire::FSectionLight> Lights,
        TConstArrayView<FBridgeGlassLighting::FSectionGlassVolume> Glass)
    {
        assert(Section.X == 1 && Section.Y == 2 && Section.Z == 3);
        assert(Opacity && Opacity->ID == 4);
        assert(Lights.Num == 1 && Lights.Data[0].ID == 5);
        assert(Glass.Num == 1 && Glass.Data[0].ID == 6);
        Call("F:commit");
    }
    void UpdateSectionGlass(const FIntVector& Section,
        TConstArrayView<FBridgeGlassLighting::FSectionGlassVolume> Glass)
    {
        assert(Section.X == 1 && Section.Y == 2 && Section.Z == 3);
        assert(Glass.Num == 1 && Glass.Data[0].ID == 6);
        Call("F:glass");
    }
    void DropColumn(const FIntPoint& Column) {
        assert(Column.X == 1 && Column.Y == 3);
        Call("F:dropColumn");
    }
    void DropSection(const FIntVector& Section) {
        assert(Section.X == 1 && Section.Y == 2 && Section.Z == 3);
        Call("F:dropSection");
    }
"""


def pass_stub(name, label, extra=""):
    return f"""
#pragma once
#include "BridgeRasterCommon.h"
#include "BridgeGlassLighting.h"
#include "BridgeWire.h"
{ 'namespace McTerrain { struct FSectionVoxelOpacity { int ID; }; }' if extra else '' }
class FBridgeRaster{name} final
{{
    std::shared_ptr<BridgeRaster::FSharedRenderState> State;
public:
    FBridgeRaster{name}(UWorld* World, std::shared_ptr<BridgeRaster::FSharedRenderState> S)
        : State(S)
    {{
        assert(World && State);
        Call("{label}:init");
    }}
    ~FBridgeRaster{name}() {{ assert(State); Call("{label}:destroy"); }}
    void Reset() {{ assert(State); Call("{label}:reset"); }}
    void UpdateFrame(const BridgeRaster::FFrameContext& Frame)
    {{
        assert(State);
        Call("{label}:frame:" + std::to_string(Frame.FrameCounter));
    }}
{extra}
}};
"""


HARNESS = r"""
#include "BridgeRasterGroup.h"
#include "BridgeRasterCommon.h"
#include "BridgeRasterFloodfill.h"

void Expect(std::initializer_list<std::string> Expected)
{
    assert(Calls == std::vector<std::string>(Expected));
    Calls.clear();
}
int main(int argc, char**)
{
    UWorld World;
    if (argc > 1) {
        FBridgeRasterGroup Group;
        Group.Initialize(&World);
        Group.Initialize(&World); // intentional overlapping-owner violation
        return 0;
    }
    {
        FBridgeRasterGroup Group;
        assert(!Group.HasAny() && !Group.HasFloodfill());
        Group.Reset();
        Group.UpdateFrame({99});
        Group.DropSection({1,2,3});
        Group.DropColumn({1,3});
        Group.CommitSection({1,2,3}, nullptr, {}, {});
        Group.UpdateSectionGlass({1,2,3}, {});
        Group.Shutdown();
        Expect({});
        assert(!Group.UpdateMaterialParameterHash(MAX_uint32));
        assert(Group.UpdateMaterialParameterHash(123));
        assert(!Group.UpdateMaterialParameterHash(123));
        assert(Group.NextFrameCounter() == 1);
        Group.Initialize(&World);
        Expect({"shared:init", "F:init", "I:init", "V:init"});
        assert(Group.HasAny() && Group.HasFloodfill());
        Group.UpdateFrame({Group.NextFrameCounter()});
        Group.Reset();
        Group.Reset();
        // Reset must preserve the frame counter and the hash unless its
        // dedicated reset hook is called at the environment reset phase.
        assert(!Group.UpdateMaterialParameterHash(123));
        Group.ResetMaterialParameterHistory();
        assert(Group.UpdateMaterialParameterHash(123));
        Group.UpdateFrame({Group.NextFrameCounter()});
        Expect({"F:frame:2", "I:frame:2", "V:frame:2",
            "F:reset", "I:reset", "V:reset", "F:reset", "I:reset", "V:reset",
            "F:frame:3", "I:frame:3", "V:frame:3"});
        McTerrain::FSectionVoxelOpacity Opacity{4};
        BridgeWire::FSectionLight Light{5};
        FBridgeGlassLighting::FSectionGlassVolume Glass{6};
        Group.CommitSection({1,2,3}, &Opacity, {&Light,1}, {&Glass,1});
        Group.UpdateSectionGlass({1,2,3}, {&Glass,1});
        Group.DropColumn({1,3});
        Group.DropSection({1,2,3});
        Expect({"F:commit","F:glass","F:dropColumn","F:dropSection"});
        Group.Shutdown();
        Group.Shutdown();
        Expect({"V:destroy", "I:destroy", "F:destroy", "shared:destroy"});
        assert(!Group.HasAny() && !Group.HasFloodfill());
        Group.Reset();
        Group.UpdateFrame({99});
        Expect({});
    }
    Expect({});
    // Fallback destruction without EndPlay must keep shared state alive.
    {
        FBridgeRasterGroup Group;
        Group.Initialize(&World);
        Expect({"shared:init", "F:init", "I:init", "V:init"});
    }
    Expect({"V:destroy", "I:destroy", "F:destroy", "shared:destroy"});
}
"""


def function_text(text, name):
    matches = list(re.finditer(r"\bABridgeViewer::" + re.escape(name) + r"\(", text))
    if len(matches) != 1:
        raise AssertionError((name, len(matches)))
    start = text.index("{", matches[0].start())
    # The functions tested here have balanced raw brace tokens (including
    # quoted literals and comments); this is only a targeted source guard.
    depth = 0
    for pos in range(start, len(text)):
        if text[pos] == "{":
            depth += 1
        elif text[pos] == "}":
            depth -= 1
            if depth == 0:
                return text[start:pos+1]
    raise AssertionError("unbalanced function")


class RasterGroupTests(unittest.TestCase):
    def setUp(self):
        self.header = (SOURCE / "BridgeViewer.h").read_text(encoding="utf8")
        self.viewer = (SOURCE / "BridgeViewer.cpp").read_text(encoding="utf8")
        self.environment = (SOURCE / "BridgeEnvironment.cpp").read_text(encoding="utf8")
        self.mesher = (SOURCE / "BridgeMesher.cpp").read_text(encoding="utf8")

    def assert_order(self, text, values):
        start = 0
        for value in values:
            start = text.index(value, start) + len(value)

    def test_no_viewer_raw_raster_ownership(self):
        for text in (self.header, self.viewer, self.environment, self.mesher):
            self.assertNotRegex(text, r"\b(?:RasterSharedState|RasterFloodfill|RasterIndirect|RasterVolumetrics|RasterFrameCounter|LastRasterMaterialParamHash)\b")
        self.assertIn("FBridgeRasterGroup RasterGroup;", self.header)

    def test_group_has_no_viewer_reference(self):
        for name in ("BridgeRasterGroup.h", "BridgeRasterGroup.cpp"):
            self.assertNotRegex((SOURCE / name).read_text(), r"\bABridgeViewer\b|#include \"BridgeViewer.h\"")

    def test_init_and_shutdown_position(self):
        self.assert_order(function_text(self.viewer, "BeginPlay"), [
            "LightingLod = MakeUnique", "RasterGroup.Initialize(GetWorld())", "LavaLighting = MakeUnique"])
        self.assert_order(function_text(self.viewer, "EndPlay"), [
            "Disconnect()", "WaterOptics.Reset()", "RasterGroup.Shutdown()", "LightingLod.Reset()"])

    def test_one_raster_retirement_per_scene_then_invalidate_materials(self):
        self.assert_order(function_text(self.viewer, "ClearTerrain"), [
            "GlassLighting.Reset()", "RasterGroup.Reset()", "EResetStage::RasterBeforeEnvironment",
            "EndShellLod->ResetWorld()",
            "WaterOptics->Reset()", "WaterParticles->Reset()", "ResetEnvironment(Transition)"])
        self.assert_order(function_text(self.environment, "ResetEnvironment"), [
            "LightingLod->Reset(GetWorld())", "RasterGroup.ResetMaterialParameterHistory()",
            "EResetStage::MaterialHistoryInvalidated", "PrecipitationColumns.Reset()"])
        self.assertEqual(self.viewer.count("RasterGroup.Reset();"), 1)
        self.assertNotIn("RasterGroup.Reset();", self.environment)
        self.assertEqual(self.environment.count("RasterGroup.ResetMaterialParameterHistory();"), 1)

    def test_frame_dispatch_and_glass_guards(self):
        self.assert_order(function_text(self.environment, "UpdateRasterPipeline"), [
            "if (!RasterGroup.HasAny())", "MaterialParamHash", "RasterGroup.UpdateMaterialParameterHash",
            "UpdateTerrainLightingParameters()", "BridgeRaster::FFrameContext Frame", "if (Frame.bRasterModeActive)",
            "Frame.SceneRevision = SceneState.Serial()", "Frame.FrameCounter = RasterGroup.NextFrameCounter()",
            "RasterGroup.UpdateFrame(Frame)"])
        self.assert_order(function_text(self.environment, "ApplySectionGlass"), [
            "GlassLighting.Receive", "if (!bDefer && RasterGroup.HasFloodfill())",
            "GlassLighting.CopySectionVolumes", "RasterGroup.UpdateSectionGlass"])

    def test_mesher_pass_forwarding(self):
        self.assert_order(self.mesher, ["GlassLighting.Drop(FIntVector(X, Y, Z))",
                                       "RasterGroup.DropColumn(Column)", "TerrainColumns.Remove(Column)"])
        self.assert_order(self.mesher, ["LightingLod->CommitSection(Section, &Data.Lighting",
                                       "if (RasterGroup.HasFloodfill())",
                                       "GlassLighting.CopySectionVolumes",
                                       "RasterGroup.CommitSection(Section, Data.VoxelOpacity.Get(), Staged.Lights, GlassVolumes)",
                                       "LumenTerrain->CommitSection"])
        self.assert_order(self.mesher, ["WaterOptics->RemoveSection(Section)",
                                       "RasterGroup.DropSection(Section)", "LumenTerrain->RemoveSection(Section)"])

    def test_production_group_compiled_with_instrumented_stubs(self):
        compiler = os.environ.get("CXX") or shutil.which("c++") or shutil.which("g++") or shutil.which("clang++")
        if not compiler:
            self.skipTest("No portable C++ compiler")
        with tempfile.TemporaryDirectory(prefix="vox-raster-group-") as temp:
            d = Path(temp)
            for name in ("BridgeRasterGroup.h", "BridgeRasterGroup.cpp"):
                shutil.copyfile(SOURCE / name, d / name)
            files = {
                "CoreMinimal.h": CORE,
                "BridgeRasterCommon.h": COMMON,
                "BridgeWire.h": WIRE,
                "BridgeGlassLighting.h": GLASS,
                "BridgeRasterFloodfill.h": pass_stub("Floodfill", "F", FLOODFILL_EXTRA),
                "BridgeRasterIndirect.h": pass_stub("Indirect", "I"),
                "BridgeRasterVolumetrics.h": pass_stub("Volumetrics", "V"),
                "harness.cpp": HARNESS,
            }
            for name, data in files.items():
                (d / name).write_text(data, encoding="utf8")
            result = subprocess.run([compiler, "-std=c++17", "-Wall", "-Wextra", "-Werror",
                str(d / "BridgeRasterGroup.cpp"), str(d / "harness.cpp"), "-o", str(d / "contract")],
                capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            run = subprocess.run([str(d / "contract")], capture_output=True, text=True, timeout=10)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            bad = subprocess.run([str(d / "contract"), "double-init"], cwd=d,
                                 capture_output=True, text=True, timeout=10)
            self.assertNotEqual(bad.returncode, 0, "overlapping Initialize not rejected")


if __name__ == "__main__":
    unittest.main()
