#include "ipodemu/frontend_win32.h"

#include "ipodemu/bcm2722_lcd.h"
#include "ipodemu/gpio_wheel.h"
#include "ipodemu/machine.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace ipodemu {
namespace {

constexpr wchar_t kWindowClassName[] = L"IpodEmuWin32Frontend";
constexpr int kWindowScale = 2;
constexpr u32 kInstructionsPerFrameInitial = 50000;
constexpr u32 kInstructionsPerFrameMin = 10000;
constexpr u32 kInstructionsPerFrameMax = 2000000;
constexpr u64 kTouchHoldFrames = 8;
constexpr int kWheelHoldStepPerFrame = 1;

struct ReplayFrame {
  u64 frame = 0;
  u32 buttons = 0;
  u32 wheel = 0;
  u32 touched = 0;
};

bool save_replay(const std::filesystem::path& file,
                 const std::vector<ReplayFrame>& frames,
                 std::string* error_message) {
  std::ofstream out(file, std::ios::trunc);
  if (!out) {
    if (error_message != nullptr) {
      *error_message = "could not open replay file for write: " + file.string();
    }
    return false;
  }

  for (const ReplayFrame& frame : frames) {
    out << frame.frame << ' ' << frame.buttons << ' ' << frame.wheel << ' '
        << frame.touched << '\n';
  }

  return true;
}

bool load_replay(const std::filesystem::path& file, std::vector<ReplayFrame>* frames,
                 std::string* error_message) {
  std::ifstream in(file);
  if (!in) {
    if (error_message != nullptr) {
      *error_message = "could not open replay file for read: " + file.string();
    }
    return false;
  }

  std::vector<ReplayFrame> parsed;
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty()) {
      continue;
    }

    std::istringstream iss(line);
    ReplayFrame frame;
    if (!(iss >> frame.frame >> frame.buttons >> frame.wheel >> frame.touched)) {
      continue;
    }
    parsed.push_back(frame);
  }

  *frames = std::move(parsed);
  return true;
}

bool framebuffer_has_visual_content(const std::vector<u32>& framebuffer) {
  if (framebuffer.empty()) {
    return false;
  }

  const u32 first = framebuffer.front();
  if (first != 0xFF000000u) {
    return true;
  }

  std::size_t different_count = 0;
  for (u32 px : framebuffer) {
    if (px != first) {
      ++different_count;
      if (different_count >= 32) {
        return true;
      }
    }
  }

  return false;
}

class FrontendWin32 {
public:
  FrontendWin32(Machine& machine, FrontendOptions options)
      : machine_(machine), options_(std::move(options)) {}

  int run(std::string* error_message) {
    if (!create_window(error_message)) {
      return 1;
    }

    const auto frame_time = std::chrono::milliseconds(16);

    while (running_) {
      MSG msg = {};
      while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) {
          running_ = false;
          break;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
      }

      if (!running_) {
        break;
      }

      const auto frame_start = std::chrono::steady_clock::now();

      apply_replay_or_live_input();

      CpuRunResult run_result = machine_.run_for_instructions(instructions_per_frame_);
      if (!run_result.ok) {
        if (error_message != nullptr) {
          *error_message = "runtime error: " + run_result.message;
        }
        MessageBoxA(hwnd_, run_result.message.c_str(), "iPod Emulator Error", MB_OK | MB_ICONERROR);
        return 1;
      }
      if (run_result.trapped) {
        last_action_ = "Trap: " + run_result.message;
      }

      has_lcd_activity_ = machine_.lcd().had_content() ||
                          framebuffer_has_visual_content(machine_.lcd().framebuffer_rgba());

      if (recording_) {
        recording_frames_.push_back(
            ReplayFrame{frame_counter_ - recording_start_frame_, buttons_, wheel_value_,
                        touched_ ? 1u : 0u});
      }

      if (touch_release_frame_ != 0 && frame_counter_ >= touch_release_frame_) {
        touched_ = false;
        touch_release_frame_ = 0;
      }

      update_title();

      InvalidateRect(hwnd_, nullptr, FALSE);
      UpdateWindow(hwnd_);

      ++frame_counter_;

      const auto elapsed = std::chrono::steady_clock::now() - frame_start;
      tune_instruction_budget(elapsed, run_result);
      if (elapsed < frame_time) {
        std::this_thread::sleep_for(frame_time - elapsed);
      }
    }

    return 0;
  }

private:
  bool create_window(std::string* error_message) {
    HINSTANCE instance = GetModuleHandleW(nullptr);

    WNDCLASSW wc = {};
    wc.lpfnWndProc = &FrontendWin32::wnd_proc;
    wc.hInstance = instance;
    wc.lpszClassName = kWindowClassName;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);

    if (RegisterClassW(&wc) == 0) {
      if (GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        if (error_message != nullptr) {
          *error_message = "RegisterClassW failed";
        }
        return false;
      }
    }

    const int width = static_cast<int>(Bcm2722Lcd::kWidth) * kWindowScale;
    const int height = static_cast<int>(Bcm2722Lcd::kHeight) * kWindowScale;

    hwnd_ = CreateWindowExW(0, kWindowClassName, L"iPod Emulator", WS_OVERLAPPEDWINDOW,
                            CW_USEDEFAULT, CW_USEDEFAULT, width, height, nullptr,
                            nullptr, instance, this);
    if (hwnd_ == nullptr) {
      if (error_message != nullptr) {
        *error_message = "CreateWindowExW failed";
      }
      return false;
    }

    ShowWindow(hwnd_, SW_SHOW);
    UpdateWindow(hwnd_);
    return true;
  }

  void update_title() {
    std::wstring title = L"iPod Emulator - frame=" + std::to_wstring(frame_counter_) +
                         L" insn=" + std::to_wstring(machine_.instructions());
    if (recording_) {
      title += L" [REC]";
    }
    if (replay_playing_) {
      title += L" [REPLAY]";
    }
    if (!last_action_.empty()) {
      title += L" - ";
      title.append(last_action_.begin(), last_action_.end());
    }
    SetWindowTextW(hwnd_, title.c_str());
  }

  void tune_instruction_budget(std::chrono::steady_clock::duration elapsed,
                               const CpuRunResult& run_result) {
    const auto elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count();

    if (run_result.trapped && run_result.trap_type != ExceptionType::software_interrupt) {
      instructions_per_frame_ =
          std::max(kInstructionsPerFrameMin, instructions_per_frame_ / 2);
      return;
    }

    if (elapsed_ms < 12) {
      const u32 grown = instructions_per_frame_ + (instructions_per_frame_ / 4) + 1024;
      instructions_per_frame_ = std::min(kInstructionsPerFrameMax, grown);
      return;
    }

    if (elapsed_ms > 20) {
      const u32 shrunk = instructions_per_frame_ - (instructions_per_frame_ / 5);
      instructions_per_frame_ = std::max(kInstructionsPerFrameMin, shrunk);
    }
  }

  void apply_replay_or_live_input() {
    if (replay_playing_ && replay_cursor_ < replay_frames_.size()) {
      const u64 elapsed_replay_frame =
          frame_counter_ >= replay_start_frame_ ? frame_counter_ - replay_start_frame_ : 0;
      while (replay_cursor_ < replay_frames_.size() &&
             replay_frames_[replay_cursor_].frame <= elapsed_replay_frame) {
        const ReplayFrame& frame = replay_frames_[replay_cursor_];
        buttons_ = frame.buttons;
        wheel_value_ = frame.wheel;
        touched_ = frame.touched != 0;
        ++replay_cursor_;
      }
      if (replay_cursor_ >= replay_frames_.size()) {
        replay_playing_ = false;
        last_action_ = "Replay end";
      }
    }

    if (!replay_playing_) {
      if (wheel_ccw_held_) {
        rotate_wheel(-kWheelHoldStepPerFrame);
      }
      if (wheel_cw_held_) {
        rotate_wheel(kWheelHoldStepPerFrame);
      }
    }

    machine_.input().set_buttons(buttons_);
    if (replay_playing_) {
      machine_.input().set_wheel_value(wheel_value_);
      machine_.input().set_wheel_touched(touched_);
    } else {
      machine_.input().set_wheel_touched(touched_);
      wheel_value_ = machine_.input().wheel_value();
    }
  }

  void rotate_wheel(int delta_steps) {
    const int current = static_cast<int>(wheel_value_ % 96u);
    int next = current + delta_steps;
    next %= 96;
    if (next < 0) {
      next += 96;
    }
    machine_.input().enqueue_wheel_delta(delta_steps);
    wheel_value_ = static_cast<u32>(next);
    touched_ = true;
    touch_release_frame_ = frame_counter_ + kTouchHoldFrames;
  }

  void set_button(u32 mask, bool pressed) {
    if (pressed) {
      buttons_ |= mask;
    } else {
      buttons_ &= ~mask;
    }
  }

  void handle_key(UINT vk, bool pressed) {
    if (vk == VK_F2 && pressed) {
      recording_ = !recording_;
      if (recording_) {
        recording_frames_.clear();
        recording_start_frame_ = frame_counter_;
        replay_playing_ = false;
        last_action_ = "REC on";
      } else {
        last_action_ = "REC off";
      }
      return;
    }

    if (vk == VK_F3 && pressed) {
      std::string save_error;
      if (save_replay(options_.replay_file, recording_frames_, &save_error)) {
        last_action_ = "Replay saved";
      } else {
        last_action_ = "Replay save failed";
      }
      return;
    }

    if (vk == VK_F4 && pressed) {
      if (replay_playing_) {
        replay_playing_ = false;
        last_action_ = "Replay stop";
      } else {
        std::string load_error;
        if (load_replay(options_.replay_file, &replay_frames_, &load_error)) {
          replay_playing_ = true;
          replay_cursor_ = 0;
          replay_start_frame_ = frame_counter_;
          recording_ = false;
          last_action_ = "Replay start";
        } else {
          last_action_ = "Replay load failed";
        }
      }
      return;
    }

    if (vk == VK_F5 && pressed) {
      std::string save_error;
      if (machine_.save_state(options_.state_file, &save_error)) {
        last_action_ = "State saved";
      } else {
        last_action_ = "State save failed";
      }
      return;
    }

    if (vk == VK_F9 && pressed) {
      std::string load_error;
      if (machine_.load_state(options_.state_file, &load_error)) {
        buttons_ = machine_.input().buttons();
        wheel_value_ = machine_.input().wheel_value();
        touched_ = machine_.input().touched();
        replay_playing_ = false;
        recording_ = false;
        touch_release_frame_ = 0;
        wheel_ccw_held_ = false;
        wheel_cw_held_ = false;
        has_lcd_activity_ = machine_.lcd().had_content();
        last_action_ = "State loaded";
      } else {
        last_action_ = "State load failed";
      }
      return;
    }

    // During replay, ignore live control input so playback stays deterministic.
    if (replay_playing_) {
      return;
    }

    switch (vk) {
    case VK_UP:
      set_button(kButtonMenu, pressed);
      break;
    case VK_DOWN:
      set_button(kButtonPlayPause, pressed);
      break;
    case VK_LEFT:
      set_button(kButtonPrev, pressed);
      break;
    case VK_RIGHT:
      set_button(kButtonNext, pressed);
      break;
    case VK_RETURN:
    case VK_SPACE:
      set_button(kButtonSelect, pressed);
      break;
    case 'Q':
      wheel_ccw_held_ = pressed;
      if (pressed) {
        rotate_wheel(-1);
      }
      break;
    case 'E':
      wheel_cw_held_ = pressed;
      if (pressed) {
        rotate_wheel(1);
      }
      break;
    default:
      break;
    }
  }

  void paint(HDC hdc) {
    const auto& real_framebuffer = machine_.lcd().framebuffer_rgba();
    if (real_framebuffer.empty()) {
      return;
    }

    RECT rect = {};
    GetClientRect(hwnd_, &rect);

    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = static_cast<LONG>(Bcm2722Lcd::kWidth);
    bmi.bmiHeader.biHeight = -static_cast<LONG>(Bcm2722Lcd::kHeight);
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    if (!has_lcd_activity_) {
      RECT full = {};
      GetClientRect(hwnd_, &full);

      HBRUSH brush_a = CreateSolidBrush(RGB(10, 90, 180));
      HBRUSH brush_b = CreateSolidBrush(RGB(220, 120, 20));
      HBRUSH brush_c = CreateSolidBrush(RGB(20, 160, 80));

      RECT top = {full.left, full.top, full.right, full.top + ((full.bottom - full.top) / 3)};
      RECT mid = {full.left, top.bottom, full.right, top.bottom + ((full.bottom - full.top) / 3)};
      RECT bot = {full.left, mid.bottom, full.right, full.bottom};
      FillRect(hdc, &top, brush_a);
      FillRect(hdc, &mid, brush_b);
      FillRect(hdc, &bot, brush_c);

      DeleteObject(brush_a);
      DeleteObject(brush_b);
      DeleteObject(brush_c);

      SetBkMode(hdc, TRANSPARENT);
      SetTextColor(hdc, RGB(255, 255, 255));
      TextOutW(hdc, 16, 16, L"Frontend OK", 11);
      TextOutW(hdc, 16, 40, L"Emulator running, waiting for LCD content", 40);
      TextOutW(hdc, 16, 64, L"Use real firmware/game assets for non-test UI", 43);
      return;
    }

    StretchDIBits(hdc, 0, 0, rect.right - rect.left, rect.bottom - rect.top, 0, 0,
                  static_cast<int>(Bcm2722Lcd::kWidth), static_cast<int>(Bcm2722Lcd::kHeight),
                  real_framebuffer.data(), &bmi, DIB_RGB_COLORS, SRCCOPY);
  }

  LRESULT on_message(UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_CLOSE:
      running_ = false;
      DestroyWindow(hwnd_);
      return 0;
    case WM_DESTROY:
      running_ = false;
      PostQuitMessage(0);
      return 0;
    case WM_KEYDOWN:
      handle_key(static_cast<UINT>(wparam), true);
      return 0;
    case WM_KEYUP:
      handle_key(static_cast<UINT>(wparam), false);
      return 0;
    case WM_MOUSEWHEEL: {
      const int delta = GET_WHEEL_DELTA_WPARAM(wparam);
      if (delta != 0 && !replay_playing_) {
        rotate_wheel(delta / WHEEL_DELTA);
      }
      return 0;
    }
    case WM_PAINT: {
      PAINTSTRUCT ps = {};
      HDC hdc = BeginPaint(hwnd_, &ps);
      paint(hdc);
      EndPaint(hwnd_, &ps);
      return 0;
    }
    default:
      return DefWindowProcW(hwnd_, message, wparam, lparam);
    }
  }

  static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT message, WPARAM wparam,
                                   LPARAM lparam) {
    FrontendWin32* self = nullptr;

    if (message == WM_NCCREATE) {
      auto* cs = reinterpret_cast<CREATESTRUCTW*>(lparam);
      self = static_cast<FrontendWin32*>(cs->lpCreateParams);
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
      self->hwnd_ = hwnd;
    } else {
      self = reinterpret_cast<FrontendWin32*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self != nullptr) {
      return self->on_message(message, wparam, lparam);
    }

    return DefWindowProcW(hwnd, message, wparam, lparam);
  }

  Machine& machine_;
  FrontendOptions options_;

  HWND hwnd_ = nullptr;
  bool running_ = true;

  u64 frame_counter_ = 0;
  u64 touch_release_frame_ = 0;

  u32 buttons_ = 0;
  u32 wheel_value_ = 0;
  bool touched_ = false;

  bool recording_ = false;
  std::vector<ReplayFrame> recording_frames_;
  u64 recording_start_frame_ = 0;

  bool replay_playing_ = false;
  std::vector<ReplayFrame> replay_frames_;
  std::size_t replay_cursor_ = 0;
  u64 replay_start_frame_ = 0;
  bool wheel_ccw_held_ = false;
  bool wheel_cw_held_ = false;
  u32 instructions_per_frame_ = kInstructionsPerFrameInitial;

  std::string last_action_;
  bool has_lcd_activity_ = false;
};

} // namespace

int run_frontend_win32(Machine& machine, const FrontendOptions& options,
                       std::string* error_message) {
  FrontendWin32 app(machine, options);
  return app.run(error_message);
}

} // namespace ipodemu
