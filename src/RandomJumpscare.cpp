// Random Jumpscare - step 1.
// - Registers a Mod Menu module (the module's own on/off = master switch).
// - Every "Check every (s)" seconds it rolls "Chance (%)". On success a placeholder
//   jumpscare (magenta full-screen flash, 1.5 s) plays, then the character's effect:
//     Foxy       -> pulsing red light over the screen
//     Springtrap -> screen cuts to black, stays black, fades back in over 1 s
//   A thin bar at the top shrinks while the effect is running (time left).
// - After a jumpscare the counting restarts from zero (no back-to-back triggers).
// - Everything is drawn with filled rectangles through pl::modmenu::submitDrawCommands,
//   exactly like the Bad Apple mod, so no custom shaders are needed.
// Step 2 will replace the placeholder with the real video clips + sound.
#include <pl/Mod.hpp>
#include <pl/Input.hpp>
#include <pl/ModMenu.hpp>

#include "FontData.h"
#include "Survey.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;

constexpr const char *kModuleId = "random_jumpscare.module";
constexpr const char *kFontId = "rj_font";
constexpr const char *kSurveyKey = "survey";        // debug switch, never saved
constexpr const char *kCharKey = "character";      // 0 = Random, 1 = Foxy, 2 = Springtrap
constexpr const char *kIntervalKey = "interval";    // seconds between chance rolls
constexpr const char *kChanceKey = "chance";        // percent per roll
constexpr const char *kEffectKey = "effectTime";    // seconds the effect lasts
constexpr const char *kSwapKey = "swapRB";          // use if red shows up as blue
constexpr const char *kDarkKey = "darkness";        // Springtrap: how black the screen gets (%)
constexpr const char *kRedKey = "redStrength";      // Foxy: how strong the red is (%)

constexpr int kRandom = 0;
constexpr int kFoxy = 1;
constexpr int kSpringtrap = 2;

constexpr double kScareMs = 1500.0;  // placeholder jumpscare length (step 2: the real clip)
constexpr double kFadeMs = 1000.0;   // Springtrap fade-back-in

bool parseBool(std::string_view v, bool fallback) {
  if (v == "true" || v == "1" || v == "on") return true;
  if (v == "false" || v == "0" || v == "off") return false;
  return fallback;
}

int parseInt(std::string_view v, int fallback) {
  std::string t(v);
  char *end = nullptr;
  errno = 0;
  const long p = std::strtol(t.c_str(), &end, 10);
  if (end == t.c_str() || *end != '\0' || errno == ERANGE) return fallback;
  return static_cast<int>(p);
}

// The menu may report a radio choice by its index ("0", "1") or by its label.
int parseCharacter(std::string_view v, int fallback) {
  const std::string t(v);
  if (t.find("Foxy") != std::string::npos) return kFoxy;
  if (t.find("Springtrap") != std::string::npos) return kSpringtrap;
  if (t.find("Random") != std::string::npos) return kRandom;
  const char *p = t.c_str();
  char *end = nullptr;
  const long n = std::strtol(p, &end, 10);
  if (end == p || *end != '\0') return fallback;
  return static_cast<int>(std::clamp<long>(n, 0, 2));
}

// ARGB colour. If red looks blue in game, turn on "Swap red/blue" in the menu.
uint32_t argb(bool swapRB, int a, int r, int g, int b) {
  const uint32_t A = static_cast<uint32_t>(std::clamp(a, 0, 255));
  const uint32_t R = static_cast<uint32_t>(std::clamp(r, 0, 255));
  const uint32_t G = static_cast<uint32_t>(std::clamp(g, 0, 255));
  const uint32_t B = static_cast<uint32_t>(std::clamp(b, 0, 255));
  return swapRB ? ((A << 24) | (B << 16) | (G << 8) | R) : ((A << 24) | (R << 16) | (G << 8) | B);
}

pl::modmenu::DrawCommand rect(float x, float y, float w, float h, uint32_t color) {
  return {.type = pl::modmenu::DrawCommandType::RectFilled, .x = x, .y = y, .w = w, .h = h,
          .color = color};
}

pl::modmenu::DrawCommand label(float x, float y, float size, uint32_t color, std::string text) {
  return {.type = pl::modmenu::DrawCommandType::Text, .x = x, .y = y, .color = color, .size = size,
          .text = std::move(text), .fontId = kFontId};
}

std::string mmss(double ms) {
  const int total = static_cast<int>(std::ceil(std::max(0.0, ms) / 1000.0));
  return std::to_string(total / 60) + ":" + (total % 60 < 10 ? "0" : "") + std::to_string(total % 60);
}

// ------------------------------------------------------------ saved settings
// Plain "key=value" lines in <mod config dir>/jumpscare_settings.txt.
struct SavedSettings {
  int character = kRandom, interval = 30, chance = 20, effect = 15, darkness = 80, redStrength = 85;
  bool swapRB = false;
};

std::filesystem::path settingsPath() {
  const auto mod = pl::mod::NativeMod::current();
  if (!mod) return {};
  return std::filesystem::path(mod->getConfigDir()) / "jumpscare_settings.txt";
}

SavedSettings readSettings(const std::filesystem::path &path) {
  SavedSettings s;
  if (path.empty()) return s;
  std::ifstream in(path);
  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    const auto eq = line.find('=');
    if (eq == std::string::npos) continue;
    const std::string key = line.substr(0, eq);
    const std::string value = line.substr(eq + 1);
    if (key == kCharKey) s.character = std::clamp(parseInt(value, s.character), 0, 2);
    else if (key == kIntervalKey) s.interval = std::clamp(parseInt(value, s.interval), 5, 300);
    else if (key == kChanceKey) s.chance = std::clamp(parseInt(value, s.chance), 0, 100);
    else if (key == kEffectKey) s.effect = std::clamp(parseInt(value, s.effect), 5, 120);
    else if (key == kSwapKey) s.swapRB = parseBool(value, s.swapRB);
    else if (key == kDarkKey) s.darkness = std::clamp(parseInt(value, s.darkness), 10, 100);
    else if (key == kRedKey) s.redStrength = std::clamp(parseInt(value, s.redStrength), 10, 100);
  }
  return s;
}

bool writeSettings(const std::filesystem::path &path, const SavedSettings &s) {
  if (path.empty()) return false;
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  std::ofstream out(path, std::ios::trunc);
  if (!out) return false;
  out << kCharKey << '=' << s.character << '\n'
      << kIntervalKey << '=' << s.interval << '\n'
      << kChanceKey << '=' << s.chance << '\n'
      << kEffectKey << '=' << s.effect << '\n'
      << kSwapKey << '=' << (s.swapRB ? "true" : "false") << '\n'
      << kDarkKey << '=' << s.darkness << '\n'
      << kRedKey << '=' << s.redStrength << '\n';
  return static_cast<bool>(out);
}

enum class Phase { Idle, Scare, Effect };

class JumpscareMod {
public:
  static JumpscareMod &instance() {
    static JumpscareMod mod;
    return mod;
  }

  JumpscareMod() : mSelf(*ll::mod::NativeMod::current()) {}
  [[nodiscard]] ll::mod::NativeMod &getSelf() const { return mSelf; }

  bool load() {
    getSelf().getLogger().info("RandomJumpscare loaded");
    return true;
  }

  bool enable() {
    loadSaved();
    const bool ok =
        pl::modmenu::ModuleBuilder(kModuleId, "Random Jumpscare")
            .modId(getSelf().getId())
            .description("Random jumpscares with annoying effects. Turn this module on to start.")
            .defaultEnabled(false)
            .onToggle(onModuleToggle)
            .config(kCharKey, "Character", pl::modmenu::ConfigType::Radio,
                    std::to_string(mChar.load()), "Random,Foxy,Springtrap")
            .config(kIntervalKey, "Check every (seconds)", pl::modmenu::ConfigType::SliderInt,
                    std::to_string(mInterval.load()), "5", "300")
            .config(kChanceKey, "Chance per check (%)", pl::modmenu::ConfigType::SliderInt,
                    std::to_string(mChance.load()), "0", "100")
            .config(kEffectKey, "Effect time (seconds)", pl::modmenu::ConfigType::SliderInt,
                    std::to_string(mEffect.load()), "5", "120")
            .config(kDarkKey, "Springtrap darkness (%)", pl::modmenu::ConfigType::SliderInt,
                    std::to_string(mDark.load()), "10", "100")
            .config(kRedKey, "Foxy red strength (%)", pl::modmenu::ConfigType::SliderInt,
                    std::to_string(mRed.load()), "10", "100")
            .config(kSwapKey, "Swap red/blue (if red looks blue)", pl::modmenu::ConfigType::Toggle,
                    mSwapRB ? "true" : "false")
            .config(kSurveyKey, "Debug: input survey (writes input_survey.txt)",
                    pl::modmenu::ConfigType::Toggle, "false")
            .onConfigChanged(onConfigChanged)
            .registerModule();
    if (!ok) {
      getSelf().getLogger().error("Failed to register module");
      return false;
    }
    getSelf().getLogger().info("Registered module");
    if (!pl::modmenu::registerFont(kFontId, std::span<const unsigned char>(rjfont::kData, rjfont::kSize)))
      getSelf().getLogger().warn("Could not register countdown font");
    if (!mInputHooked.exchange(true)) {
      pl::input::registerKeyCallback([](const pl::input::KeyEvent &e) {
        instance().logInput("KEY code=" + std::to_string(e.keyCode) + (e.isKeyDown ? " down" : " up"));
        return false;  // survey only watches, never consumes
      });
      pl::input::registerTouchCallback([](const pl::input::TouchEvent &e) {
        if (e.action != 2)  // skip "move" so the file does not fill up while dragging
          instance().logInput("TOUCH action=" + std::to_string(e.action) + " id=" + std::to_string(e.pointerId) +
                              " x=" + std::to_string(static_cast<int>(e.x)) + " y=" + std::to_string(static_cast<int>(e.y)));
        return false;
      });
      pl::input::registerMouseCallback([](const pl::input::MouseEvent &e) {
        instance().logInput("MOUSE button=" + std::to_string(e.button) + (e.isDown ? " down" : " up"));
        return false;
      });
    }
    startWorker();
    return true;
  }

  bool disable() {
    stopWorker();
    flushSettings();
    clearOverlay();
    pl::modmenu::unregisterModule(kModuleId);
    getSelf().getLogger().info("Disabled");
    return true;
  }

  bool unload() {
    stopWorker();
    flushSettings();
    pl::modmenu::unregisterModule(kModuleId);
    return true;
  }

private:
  ll::mod::NativeMod &mSelf;
  std::atomic_bool mActive{false};
  std::atomic_bool mRunning{false};
  std::atomic_bool mReset{false};
  std::atomic_int mChar{kRandom}, mInterval{30}, mChance{20}, mEffect{15}, mDark{80}, mRed{85};
  std::atomic_bool mSwapRB{false};
  std::atomic<long long> mDirtyAtMs{0};  // 0 = nothing to save
  std::atomic_bool mSurvey{false};
  std::atomic_bool mInputHooked{false};
  std::mutex mSurveyMutex;
  std::string mSurveyMsg;                 // shown on screen for a while after the survey
  std::atomic<long long> mSurveyMsgUntil{0};
  std::thread mWorker;

  static void onModuleToggle(std::string_view id, bool enabled) {
    instance().handleToggle(id, enabled);
  }
  static void onConfigChanged(std::string_view id, std::string_view key, std::string_view value) {
    instance().handleConfig(id, key, value);
  }

  static long long nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count() + 1;
  }

  void loadSaved() {
    const SavedSettings s = readSettings(settingsPath());
    mChar = s.character; mInterval = s.interval; mChance = s.chance;
    mEffect = s.effect; mSwapRB = s.swapRB; mDark = s.darkness; mRed = s.redStrength;
  }

  void flushSettings() {
    if (mDirtyAtMs.exchange(0) == 0) return;
    SavedSettings s;
    s.character = mChar; s.interval = mInterval; s.chance = mChance;
    s.effect = mEffect; s.swapRB = mSwapRB; s.darkness = mDark; s.redStrength = mRed;
    if (!writeSettings(settingsPath(), s))
      getSelf().getLogger().warn("Could not save settings");
  }

  // Saves ~0.4 s after the last change, so dragging a slider does not write on every tick.
  void saveIfIdle() {
    const long long t = mDirtyAtMs.load();
    if (t != 0 && nowMs() - t >= 400) flushSettings();
  }

  void clearOverlay() {
    pl::modmenu::submitDrawCommands(kModuleId, std::span<const pl::modmenu::DrawCommand>{});
  }

  void handleToggle(std::string_view id, bool enabled) {
    if (id != kModuleId) return;
    if (enabled) {
      mReset = true;  // start counting from zero
      mActive = true;
    } else {
      mActive = false;
      mReset = true;
      clearOverlay();
    }
    getSelf().getLogger().info(enabled ? "Module enabled" : "Module disabled");
  }

  fs::path surveyPath() { return settingsPath().parent_path() / "input_survey.txt"; }

  void logInput(const std::string &line) {
    if (!mSurvey) return;
    std::lock_guard<std::mutex> lock(mSurveyMutex);
    std::ofstream out(surveyPath(), std::ios::app);
    if (out) out << line << '\n';
  }

  void runSurvey() {
    std::thread([this] {
      const fs::path path = surveyPath();
      std::string err;
      const std::string lib = survey::findMapPath("libminecraftpe.so");
      std::vector<std::string> found;
      if (lib.empty()) err = "libminecraftpe.so not found in /proc/self/maps";
      else found = survey::scanExports(lib, {"key", "input", "touch", "mouse", "button", "gamepad", "controller", "android_app"}, err);
      {
        std::lock_guard<std::mutex> lock(mSurveyMutex);
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::ofstream out(path, std::ios::trunc);
        out << "# Input survey. lib=" << lib << "\n# error=" << err << "\n# symbols=" << found.size() << "\n";
        for (const auto &l : found) out << l << '\n';
        out << "# --- live input log below: press E, Q, click left/right or tap the on-screen buttons, then send this file ---\n";
      }
      {
        std::lock_guard<std::mutex> lock(mSurveyMutex);
        mSurveyMsg = err.empty() ? "Survey saved: " + std::to_string(found.size()) + " symbols" : "Survey error: " + err;
      }
      mSurveyMsgUntil = nowMs() + 15000;
      getSelf().getLogger().info("Input survey written");
    }).detach();
  }

  void handleConfig(std::string_view id, std::string_view key, std::string_view value) {
    if (id != kModuleId) return;
    if (key == kSurveyKey) {
      const bool on = parseBool(value, false);
      mSurvey = on;
      if (on) runSurvey();
      return;
    }
    if (key == kCharKey) mChar = parseCharacter(value, mChar.load());
    else if (key == kIntervalKey) mInterval = std::clamp(parseInt(value, mInterval.load()), 5, 300);
    else if (key == kChanceKey) mChance = std::clamp(parseInt(value, mChance.load()), 0, 100);
    else if (key == kEffectKey) mEffect = std::clamp(parseInt(value, mEffect.load()), 5, 120);
    else if (key == kSwapKey) mSwapRB = parseBool(value, mSwapRB.load());
    else if (key == kDarkKey) mDark = std::clamp(parseInt(value, mDark.load()), 10, 100);
    else if (key == kRedKey) mRed = std::clamp(parseInt(value, mRed.load()), 10, 100);
    else return;
    mDirtyAtMs = nowMs();
  }

  void startWorker() {
    if (mRunning.exchange(true)) return;
    mWorker = std::thread([this] { workerLoop(); });
  }

  void stopWorker() {
    if (!mRunning.exchange(false)) return;
    if (mWorker.joinable()) mWorker.join();
  }

  void workerLoop() {
    using clock = std::chrono::steady_clock;
    std::mt19937 rng{std::random_device{}()};
    Phase phase = Phase::Idle;
    int chara = kFoxy;
    auto phaseStart = clock::now();
    bool drawing = false;

    while (mRunning) {
      if (mReset.exchange(false)) {
        phase = Phase::Idle;
        phaseStart = clock::now();
      }
      std::vector<pl::modmenu::DrawCommand> cmds;
      if (mActive) {
        const auto now = clock::now();
        const double sinceMs = std::chrono::duration<double, std::milli>(now - phaseStart).count();
        const bool swap = mSwapRB.load();

        switch (phase) {
          case Phase::Idle:
            if (sinceMs >= mInterval.load() * 1000.0) {
              phaseStart = now;  // a failed roll also restarts the count
              const int roll = std::uniform_int_distribution<int>(1, 100)(rng);
              if (roll <= mChance.load()) {
                const int pick = mChar.load();
                chara = pick == kRandom ? std::uniform_int_distribution<int>(kFoxy, kSpringtrap)(rng) : pick;
                phase = Phase::Scare;
              }
            }
            break;

          case Phase::Scare:
            // Placeholder for the video clip (step 2): magenta full-screen flash.
            cmds.push_back(rect(0.f, 0.f, 10000.f, 10000.f, argb(swap, 255, 255, 0, 255)));
            if (sinceMs >= kScareMs) {
              phase = Phase::Effect;
              phaseStart = now;
            }
            break;

          case Phase::Effect: {
            const double totalMs = mEffect.load() * 1000.0;
            if (sinceMs >= totalMs) {
              // Effect over: back to normal, and the chance count restarts from zero.
              phase = Phase::Idle;
              phaseStart = now;
              break;
            }
            const double leftMs = totalMs - sinceMs;
            if (chara == kSpringtrap) {
              // Instant black, hold, then fade back in over the last second.
              const double maxAlpha = 255.0 * mDark.load() / 100.0;
              const int alpha = leftMs >= kFadeMs ? static_cast<int>(maxAlpha) : static_cast<int>(maxAlpha * leftMs / kFadeMs);
              cmds.push_back(rect(0.f, 0.f, 10000.f, 10000.f, argb(swap, alpha, 0, 0, 0)));
            } else {
              // Foxy: red light pulsing 1.5 times per second, fading out in the last second.
              const double pulse = 0.5 * (1.0 - std::cos(2.0 * 3.14159265358979 * 1.5 * sinceMs / 1000.0));
              double strength = (255.0 * mRed.load() / 100.0) * (0.6 + 0.4 * pulse);
              if (leftMs < kFadeMs) strength *= leftMs / kFadeMs;
              cmds.push_back(rect(0.f, 0.f, 10000.f, 10000.f, argb(swap, static_cast<int>(strength), 255, 0, 0)));
            }
            // Time-left bar (text countdown comes in a later step).
            const float frac = static_cast<float>(leftMs / totalMs);
            cmds.push_back(rect(20.f, 20.f, 600.f, 14.f, argb(swap, 120, 0, 0, 0)));
            cmds.push_back(rect(20.f, 20.f, 600.f * frac, 14.f, argb(swap, 255, 255, 255, 255)));
            cmds.push_back(label(20.f, 42.f, 30.f, argb(swap, 255, 255, 255, 255),
                                 std::string(chara == kSpringtrap ? "Springtrap " : "Foxy ") + mmss(leftMs)));
            break;
          }
        }

      }

      if (nowMs() < mSurveyMsgUntil.load()) {
        std::string msg;
        {
          std::lock_guard<std::mutex> lock(mSurveyMutex);
          msg = mSurveyMsg;
        }
        cmds.push_back(rect(20.f, 80.f, 700.f, 70.f, argb(false, 190, 0, 0, 0)));
        cmds.push_back(label(30.f, 90.f, 26.f, argb(false, 255, 255, 255, 255), msg));
        cmds.push_back(label(30.f, 120.f, 20.f, argb(false, 255, 200, 200, 200), "File: input_survey.txt in the mod's config folder"));
      }

      if (!cmds.empty()) {
        pl::modmenu::submitDrawCommands(kModuleId, cmds);
        drawing = true;
      } else if (drawing) {
        clearOverlay();
        drawing = false;
      }
      saveIfIdle();
      std::this_thread::sleep_for(std::chrono::milliseconds(33));
    }
  }
};

} // namespace

PL_REGISTER_MOD(JumpscareMod, JumpscareMod::instance())
