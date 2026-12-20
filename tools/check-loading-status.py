#!/usr/bin/env python3
"""The status loading screen (#219): step texts, pt-BR figures and percentage, and the wiring
of its EDEN_LOADING_STATUS switch and shader."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
source = r'''#include "loading_status.h"
#include "hud.h"
#include <cstdio>
#include <string>
#include <string_view>

static int failures = 0;

static void Equal(std::string_view got, std::string_view want, const char* what)
{
    if (got == want)
        return;
    std::fprintf(stderr, "FAIL: %s: got '%s', want '%s'\n", what, std::string(got).c_str(),
                 std::string(want).c_str());
    ++failures;
}

static void EqualNum(uint64_t got, uint64_t want, const char* what)
{
    if (got == want)
        return;
    std::fprintf(stderr, "FAIL: %s: got %llu, want %llu\n", what, static_cast<unsigned long long>(got),
                 static_cast<unsigned long long>(want));
    ++failures;
}

int main()
{
    using namespace Eden::LoadingStatus;
    EqualNum(StepIndex(0), 0, "StepIndex(0)");
    EqualNum(StepIndex(1), 0, "StepIndex(1)");
    EqualNum(StepIndex(2), 1, "StepIndex(2)");
    EqualNum(StepIndex(3), 2, "StepIndex(3)");
    EqualNum(StepIndex(4), 3, "StepIndex(4)");
    EqualNum(StepIndex(9), 3, "StepIndex(9)");
    Equal(StepName(1), "Preparando o jogo", "StepName(1)");
    Equal(StepName(2), "Carregando o jogo", "StepName(2)");
    Equal(StepName(3), "Preparando gráficos", "StepName(3)");
    Equal(StepName(4), "Iniciando", "StepName(4)");
    Equal(StepName(0), "Preparando o jogo", "StepName(0)");
    Equal(StageText(1), "etapa 1 de 4", "StageText(1)");
    Equal(StageText(2), "etapa 2 de 4", "StageText(2)");
    Equal(StageText(3), "etapa 3 de 4", "StageText(3)");
    Equal(StageText(4), "etapa 4 de 4", "StageText(4)");
    Equal(StageText(0), "etapa 1 de 4", "StageText(0)");
    Equal(StageText(9), "etapa 4 de 4", "StageText(9)");

    EqualNum(Percent(0), 0, "Percent(0)");
    EqualNum(Percent(9), 0, "Percent(9)");
    EqualNum(Percent(10), 1, "Percent(10)");
    EqualNum(Percent(500), 50, "Percent(500)");
    EqualNum(Percent(999), 99, "Percent(999)");
    EqualNum(Percent(1000), 100, "Percent(1000)");
    EqualNum(Percent(1234), 100, "Percent(1234)");

    Equal(Grouped(0), "0", "Grouped(0)");
    Equal(Grouped(812), "812", "Grouped(812)");
    Equal(Grouped(1270), "1.270", "Grouped(1270)");
    Equal(Grouped(1000000), "1.000.000", "Grouped(1000000)");
    Equal(FormatCount(812, 1270), "812 de 1.270", "FormatCount(812, 1270)");
    Equal(FormatCount(1000000, 2000000), "1.000.000 de 2.000.000", "FormatCount(1000000, 2000000)");

    Equal(FormatSize(0), "0 B", "FormatSize(0)");
    Equal(FormatSize(512), "512 B", "FormatSize(512)");
    Equal(FormatSize(999), "999 B", "FormatSize(999)");
    Equal(FormatSize(1000), "1,0 KB", "FormatSize(1000)");
    Equal(FormatSize(1250), "1,3 KB", "FormatSize(1250)");
    Equal(FormatSize(1270000), "1,3 MB", "FormatSize(1270000)");
    Equal(FormatSize(812000000), "812,0 MB", "FormatSize(812000000)");
    Equal(FormatSize(999999999), "1,0 GB", "FormatSize(999999999)");
    Equal(FormatSize(3100000000ull), "3,1 GB", "FormatSize(3100000000)");
    Equal(FormatSize(1000000000000ull), "1,0 TB", "FormatSize(1000000000000)");

    Equal(DetailText(MakeDetail(1, 0, 0, 3100000000ull)), "3,1 GB", "detail size during game load");
    Equal(DetailText(MakeDetail(2, 0, 0, 3100000000ull)), "3,1 GB", "detail size during graphics load");
    Equal(DetailText(MakeDetail(3, 812, 1270, 3100000000ull)), "812 de 1.270", "detail count during shaders");
    Equal(DetailText(MakeDetail(3, 0, 0, 3100000000ull)), "3,1 GB", "detail size without shader total");
    Equal(DetailText(MakeDetail(1, 0, 0, 0)), "", "no detail without count or size");

    // The overlay's state words: the switch defaults off, and the detail matches MakeDetail.
    Eden::Loading::SetStatusScreen(false);
    Eden::Loading::Set( Eden::Loading::Step::game);
    Eden::Loading::SetGameSize(3100000000ull);
    auto state = Eden::Loading::State();
    EqualNum(state[kStateOn], 0, "state on by default");
    Eden::Loading::SetStatusScreen(true);
    Eden::Loading::Set( Eden::Loading::Step::game);
    state = Eden::Loading::State();
    EqualNum(state[kStateOn], 1, "state switch on");
    EqualNum(state[kStateDetail], 2, "state detail kind size");
    EqualNum(state[kStateSizeTenths], 31, "state size tenths");
    EqualNum(state[kStateSizeUnit], 3, "state size unit GB");
    Eden::Loading::Set( Eden::Loading::Step::game);
    Eden::Loading::Set( Eden::Loading::Step::shaders);
    Eden::Loading::Shaders(812, 1270);
    state = Eden::Loading::State();
    EqualNum(state[kStateDetail], 1, "state detail kind count");
    Eden::Loading::SetStatusScreen(false);
    state = Eden::Loading::State();
    EqualNum(state[kStateOn], 0, "state switch off again");
    return failures ? 1 : 0;
}
'''

scratch = root / ".scratch"
scratch.mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(dir=scratch) as directory:
    cpp = Path(directory) / "loading_status.cpp"
    binary = Path(directory) / "loading_status"
    cpp.write_text(source, encoding="utf-8")
    subprocess.run(["c++", "-std=c++20", "-UNDEBUG", "-I" + str(root / "headless"), str(cpp), "-o", str(binary)],
                   check=True)
    subprocess.run([str(binary)], check=True)

main = (root / "headless/main.cpp").read_text(encoding="utf-8")
assert main.count("getenv(Eden::LoadingStatus::kSwitch)") == 1
assert main.count("Eden::Loading::SetStatusScreen(") == 1
assert main.count("Eden::Loading::SetGameSize(") == 1

baker = (root / "tools/launcher/bake-loading-text.py").read_text(encoding="utf-8")
for text in ["Preparando o jogo", "Carregando o jogo", "Preparando gráficos", "Iniciando",
             "etapa 1 de 4", "etapa 2 de 4", "etapa 3 de 4", "etapa 4 de 4", '"de"']:
    assert text in baker, text

scene = (root / "headless/loading_scene.glsl").read_text(encoding="utf-8")
text = (root / "headless/loading_text.glsl").read_text(encoding="utf-8")
assert "CARREGANDO" not in scene and "CARREGANDO" not in text
assert "loading_status_scene" in scene
for marker in ["kStateOn = 5", "kStepCap = 32.0", "kStageCap = 24.0", "kPercentCap = 44.0",
               "kBarHeight = 12.0"]:
    assert marker in scene, marker
assert "kComma" in text and "kPeriod" in text

workflow = (root / ".github/workflows/release.yml").read_text(encoding="utf-8")
assert "tools/check-loading-status.py" in workflow
print("Loading status math, pt-BR figures, switch and shader layout PASS")
