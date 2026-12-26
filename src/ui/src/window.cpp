#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <cmath>
#include <windows.h>
// (after windows.h)
#include "pq/ui/window.h"

#include <SDL3/SDL.h>
#include <vk_mem_alloc.h>
#include <vulkan/vulkan_win32.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <string>

namespace pq::ui {

namespace {

// SS.7: SDL_GetModState() is ahead of the events: after a frame that took long, a wheel turned with Ctrl held was a pan if Ctrl had been let go
// meanwhile. So the last changes of the modifier keys are kept, each with what was held before it. (UI thread: SDL's events arrive there.)
struct ModifierChange {
  uint64_t at = 0;  // the event's timestamp, ns
  SDL_Keymod before = SDL_KMOD_NONE;
};
std::array<ModifierChange, 32> gModifiers;
size_t gModifiersAt = 0;  // where the next one goes

bool SDLCALL noteModifier(void*, SDL_Event* e) {
  if ((e->type != SDL_EVENT_KEY_DOWN && e->type != SDL_EVENT_KEY_UP) || e->key.repeat) return true;
  SDL_Keymod bit = SDL_KMOD_NONE;
  switch (e->key.key) {
    case SDLK_LCTRL: bit = SDL_KMOD_LCTRL; break;
    case SDLK_RCTRL: bit = SDL_KMOD_RCTRL; break;
    case SDLK_LSHIFT: bit = SDL_KMOD_LSHIFT; break;
    case SDLK_RSHIFT: bit = SDL_KMOD_RSHIFT; break;
    case SDLK_LALT: bit = SDL_KMOD_LALT; break;
    case SDLK_RALT: bit = SDL_KMOD_RALT; break;
    default: return true;
  }
  const auto before = static_cast<SDL_Keymod>(e->type == SDL_EVENT_KEY_DOWN ? e->key.mod & ~bit : e->key.mod | bit);
  gModifiers[gModifiersAt++ % gModifiers.size()] = {e->key.timestamp, before};
  return true;
}

// What was held at an event: before the first change after it; none since: what is held now.
SDL_Keymod modsAt(uint64_t at) noexcept {
  SDL_Keymod m = SDL_GetModState();
  for (size_t i = 0; at != 0 && i < std::min(gModifiersAt, gModifiers.size()); ++i) {
    const ModifierChange& c = gModifiers[(gModifiersAt - 1 - i) % gModifiers.size()];
    if (c.at <= at) break;
    m = c.before;
  }
  return m;
}

}  // namespace

// --- Window --------------------------------------------------------------------------------------------

Result<std::unique_ptr<Window>> Window::create(const WindowOptions& options) {
  if (!SDL_InitSubSystem(SDL_INIT_VIDEO))
    return Error{ErrorCode::Unsupported, std::string("no display: SDL video init failed: ") + SDL_GetError(), {}};
  // BR25.D (ticket 2026-12-23_23-31-30): SDL counts presses up to 32 px apart as a double click ("about right for touch
  // interfaces"), so quick clicks from place to place, 5 to 20 px on each time, were nearly all double clicks. As far
  // as Windows lets two clicks be apart (4 px unless the user has set more).
  SDL_SetHint(SDL_HINT_MOUSE_DOUBLE_CLICK_RADIUS, std::to_string(std::max(4, GetSystemMetrics(SM_CXDOUBLECLK))).c_str());
  std::unique_ptr<Window> w(new Window());
  SDL_RemoveEventWatch(noteModifier, nullptr);  // (one, however many windows; SDL_Quit forgets it)
  SDL_AddEventWatch(noteModifier, nullptr);
  // SW.8: no SDL_WINDOW_VULKAN. With it SDL_CreateWindow loads the Vulkan loader and enumerates the instance
  // extensions, i.e. runs every implicit layer, on this thread while openWindowApp's worker is in vkCreateInstance;
  // RivaTuner's layer (RTSSVkLayer64) is not thread-safe there and crashed about 1 start in 40 (1 in 3 under a
  // debugger). The surface is made with vkCreateWin32SurfaceKHR on the window's HWND instead (Swapchain::create).
  SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
  if (options.hidden) flags |= SDL_WINDOW_HIDDEN;
  w->window_ = SDL_CreateWindow(options.title.c_str(), static_cast<int>(options.width), static_cast<int>(options.height), flags);
  if (!w->window_) {
    std::string err = SDL_GetError();
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    return Error{ErrorCode::Unsupported, "no display: SDL_CreateWindow failed: " + err, {}};
  }
  if (options.width >= options.minWidth && options.height >= options.minHeight) {
    w->minWidth_ = options.minWidth;
    w->minHeight_ = options.minHeight;
    w->applyMinimumSize();
  }
  return w;
}

Window::~Window() {
  if (window_) {
    SDL_DestroyWindow(window_);
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
  }
}

uint32_t Window::id() const noexcept { return SDL_GetWindowID(window_); }

std::vector<std::string> Window::instanceExtensions() {
  return {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME};
}

void Window::pixelSize(uint32_t& w, uint32_t& h) const noexcept {
  int iw = 0, ih = 0;
  if (!SDL_GetWindowSizeInPixels(window_, &iw, &ih)) iw = ih = 0;
  w = static_cast<uint32_t>(std::max(iw, 0));
  h = static_cast<uint32_t>(std::max(ih, 0));
}

bool Window::minimized() const noexcept { return (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED) != 0; }

float Window::pixelDensity() const noexcept {
  const float d = SDL_GetWindowPixelDensity(window_);
  return d > 0.0f ? d : 1.0f;
}

float Window::displayScale() const noexcept {
  const float s = SDL_GetWindowDisplayScale(window_);
  return s > 0.0f ? s : 1.0f;
}

void Window::applyMinimumSize() noexcept {
  if (minWidth_ == 0 || minHeight_ == 0) return;
  const float k = displayScale() / pixelDensity();  // window coordinates per logical px
  (void)SDL_SetWindowMinimumSize(window_, static_cast<int>(std::ceil(static_cast<float>(minWidth_) * k)),
                                 static_cast<int>(std::ceil(static_cast<float>(minHeight_) * k)));
}

// --- SDL input adapter -----------------------------------------------------------------------------------

// pq::ui::Key / Scancode / PointerButton use SDL3's numbering, so they translate by copying (but the keypad's: keyFromSdl).
static_assert(SDLK_A == 'a' && SDLK_0 == '0' && SDLK_GRAVE == '`' && SDLK_SPACE == key::kSpace);
static_assert(SDLK_RETURN == key::kReturn && SDLK_ESCAPE == key::kEscape && SDLK_BACKSPACE == key::kBackspace);
static_assert(SDLK_TAB == key::kTab && SDLK_DELETE == key::kDelete && SDLK_CAPSLOCK == key::kCapsLock);
static_assert(SDLK_F1 == key::kF1 && SDLK_F12 == key::kF1 + 11 && SDLK_UP == key::kUp && SDLK_PAGEDOWN == key::kPageDown);
static_assert(SDLK_APPLICATION == key::kApplication && SDL_SCANCODE_APPLICATION == static_cast<int>(Scancode::Application));
static_assert(SDLK_LCTRL == key::kLCtrl && SDLK_RGUI == key::kRSuper && SDLK_HOME == key::kHome);
static_assert(SDL_SCANCODE_A == static_cast<int>(Scancode::A) && SDL_SCANCODE_0 == static_cast<int>(Scancode::Num0));
static_assert(SDL_SCANCODE_F1 == static_cast<int>(Scancode::F1) && SDL_SCANCODE_UP == static_cast<int>(Scancode::Up));
static_assert(SDL_SCANCODE_LCTRL == static_cast<int>(Scancode::LCtrl) && SDL_SCANCODE_RGUI == static_cast<int>(Scancode::RSuper));
static_assert(SDL_SCANCODE_KP_DIVIDE == static_cast<int>(Scancode::KpDivide) && SDL_SCANCODE_KP_PERIOD == static_cast<int>(Scancode::KpPeriod));
static_assert(SDL_BUTTON_LEFT == 1 && SDL_BUTTON_MIDDLE == 2 && SDL_BUTTON_RIGHT == 3 && SDL_BUTTON_X2 == 5);

namespace {

Mods modsFromSdl(SDL_Keymod m) noexcept {
  uint32_t r = mod::kNone;
  if (m & SDL_KMOD_SHIFT) r |= mod::kShift;
  if (m & SDL_KMOD_CTRL) r |= mod::kCtrl;
  if (m & SDL_KMOD_ALT) r |= mod::kAlt;
  if (m & SDL_KMOD_GUI) r |= mod::kSuper;
  if (m & SDL_KMOD_CAPS) r |= mod::kCapsLock;
  return static_cast<Mods>(r);
}

// The keypad's keycodes are SDL's own (SDLK_KP_1 …) whatever Num Lock says: the plain keys' instead, as Windows has them.
Key keyFromSdl(SDL_Keycode k, SDL_Keymod m) noexcept {
  const bool digits = (m & SDL_KMOD_NUM) != 0;
  switch (k) {
    case SDLK_KP_ENTER: return key::kReturn;
    case SDLK_KP_DIVIDE: return '/';
    case SDLK_KP_MULTIPLY: return '*';
    case SDLK_KP_MINUS: return '-';
    case SDLK_KP_PLUS: return '+';
    case SDLK_KP_PERIOD: return digits ? Key{'.'} : key::kDelete;
    case SDLK_KP_0: return digits ? Key{'0'} : key::kInsert;
    case SDLK_KP_1: return digits ? Key{'1'} : key::kEnd;
    case SDLK_KP_2: return digits ? Key{'2'} : key::kDown;
    case SDLK_KP_3: return digits ? Key{'3'} : key::kPageDown;
    case SDLK_KP_4: return digits ? Key{'4'} : key::kLeft;
    case SDLK_KP_5: return digits ? Key{'5'} : key::kUnknown;
    case SDLK_KP_6: return digits ? Key{'6'} : key::kRight;
    case SDLK_KP_7: return digits ? Key{'7'} : key::kHome;
    case SDLK_KP_8: return digits ? Key{'8'} : key::kUp;
    case SDLK_KP_9: return digits ? Key{'9'} : key::kPageUp;
    default: return static_cast<Key>(k);
  }
}

}  // namespace

std::string SdlClipboard::text() {
  char* t = SDL_GetClipboardText();  // "" (never null) when empty or on error
  std::string out = t ? t : "";
  SDL_free(t);
  return out;
}

void SdlClipboard::setText(std::string_view utf8) { SDL_SetClipboardText(std::string(utf8).c_str()); }

void applyCursor(Cursor c) noexcept {
  static SDL_Cursor* cache[static_cast<size_t>(Cursor::Wait) + 1] = {};
  static Cursor applied = Cursor::Inherit;
  if (c == Cursor::Inherit) c = Cursor::Arrow;
  if (c == applied) return;
  SDL_SystemCursor id = SDL_SYSTEM_CURSOR_DEFAULT;
  switch (c) {
    case Cursor::Inherit:
    case Cursor::Arrow: id = SDL_SYSTEM_CURSOR_DEFAULT; break;
    case Cursor::Pointer: id = SDL_SYSTEM_CURSOR_POINTER; break;
    case Cursor::Text: id = SDL_SYSTEM_CURSOR_TEXT; break;
    case Cursor::Crosshair: id = SDL_SYSTEM_CURSOR_CROSSHAIR; break;
    case Cursor::Move: id = SDL_SYSTEM_CURSOR_MOVE; break;
    case Cursor::ResizeEW: id = SDL_SYSTEM_CURSOR_EW_RESIZE; break;
    case Cursor::ResizeNS: id = SDL_SYSTEM_CURSOR_NS_RESIZE; break;
    case Cursor::ResizeNWSE: id = SDL_SYSTEM_CURSOR_NWSE_RESIZE; break;
    case Cursor::ResizeNESW: id = SDL_SYSTEM_CURSOR_NESW_RESIZE; break;
    case Cursor::NotAllowed: id = SDL_SYSTEM_CURSOR_NOT_ALLOWED; break;
    case Cursor::Wait: id = SDL_SYSTEM_CURSOR_WAIT; break;
  }
  SDL_Cursor*& cur = cache[static_cast<size_t>(c)];
  if (!cur) cur = SDL_CreateSystemCursor(id);
  if (cur && SDL_SetCursor(cur)) applied = c;
}

bool translateEvent(const SDL_Event& e, float density, InputEvent& out) noexcept {
  out = InputEvent{};
  PointerEvent& p = out.pointer;
  switch (e.type) {
    case SDL_EVENT_MOUSE_MOTION:
      out.kind = InputKind::Pointer;
      p.type = PointerType::Move;
      p.pos = {e.motion.x * density, e.motion.y * density};
      p.mods = modsFromSdl(modsAt(e.common.timestamp));
      return true;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
      out.kind = InputKind::Pointer;
      p.type = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN ? PointerType::Down : PointerType::Up;
      p.button = e.button.button <= SDL_BUTTON_X2 ? static_cast<PointerButton>(e.button.button) : PointerButton::None;
      p.clickCount = e.button.clicks;
      p.pos = {e.button.x * density, e.button.y * density};
      p.mods = modsFromSdl(modsAt(e.common.timestamp));
      return true;
    case SDL_EVENT_MOUSE_WHEEL: {
      out.kind = InputKind::Pointer;
      p.type = PointerType::Wheel;
      const float flip = e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.0f : 1.0f;
      p.wheel = {e.wheel.x * flip, e.wheel.y * flip};
      p.pos = {e.wheel.mouse_x * density, e.wheel.mouse_y * density};
      p.mods = modsFromSdl(modsAt(e.common.timestamp));
      return true;
    }
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
      out.kind = InputKind::Pointer;
      p.type = PointerType::Leave;
      return true;
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
      out.kind = InputKind::Key;
      out.key.down = e.type == SDL_EVENT_KEY_DOWN;
      out.key.repeat = e.key.repeat;
      out.key.mods = modsFromSdl(e.key.mod);
      out.key.scancode = static_cast<Scancode>(e.key.scancode);
      out.key.key = keyFromSdl(e.key.key, e.key.mod);
      return true;
    case SDL_EVENT_TEXT_INPUT:
      out.kind = InputKind::Text;
      out.text = makeTextEvent(e.text.text ? e.text.text : "");
      return true;
    default: return false;
  }
}

// --- Swapchain -----------------------------------------------------------------------------------------

Result<std::unique_ptr<Swapchain>> Swapchain::create(GpuContext& gpu, Window& window, uint32_t framesInFlight) {
  if (framesInFlight == 0 || framesInFlight > kMaxSlots)
    return Error{ErrorCode::InvalidArgument, "Swapchain: framesInFlight must be 1..3", {}};
  std::unique_ptr<Swapchain> sc(new Swapchain());
  sc->gpu_ = &gpu;
  sc->window_ = &window;
  sc->framesInFlight_ = framesInFlight;
  VkWin32SurfaceCreateInfoKHR si{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
  si.hwnd = static_cast<HWND>(SDL_GetPointerProperty(SDL_GetWindowProperties(window.sdl()), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
  si.hinstance = static_cast<HINSTANCE>(SDL_GetPointerProperty(SDL_GetWindowProperties(window.sdl()), SDL_PROP_WINDOW_WIN32_INSTANCE_POINTER, nullptr));
  if (!si.hwnd) return Error{ErrorCode::Device, "the window has no HWND", {}};
  if (const VkResult r = vkCreateWin32SurfaceKHR(gpu.instance(), &si, nullptr, &sc->surface_); r != VK_SUCCESS)
    return Error{ErrorCode::Device, "vkCreateWin32SurfaceKHR failed (" + std::to_string(static_cast<int>(r)) + ")", {}};

  const VkPhysicalDevice pd = gpu.physicalDevice();
  VkBool32 presentable = VK_FALSE;
  vkGetPhysicalDeviceSurfaceSupportKHR(pd, gpu.queueFamily(), sc->surface_, &presentable);
  if (!presentable) return Error{ErrorCode::Unsupported, "the graphics queue cannot present to this window", {}};

  uint32_t nf = 0;
  vkGetPhysicalDeviceSurfaceFormatsKHR(pd, sc->surface_, &nf, nullptr);
  std::vector<VkSurfaceFormatKHR> formats(nf);
  vkGetPhysicalDeviceSurfaceFormatsKHR(pd, sc->surface_, &nf, formats.data());
  if (formats.empty()) return Error{ErrorCode::Unsupported, "surface reports no formats", {}};
  // UNORM (not SRGB): colours and blending stay in gamma space, matching the offscreen path and PQ Meter's GL.
  const VkFormat preferred[] = {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM};
  sc->format_ = VK_FORMAT_UNDEFINED;
  for (VkFormat want : preferred) {
    for (const auto& f : formats)
      if (f.format == want && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
        sc->format_ = f.format;
        sc->colorSpace_ = f.colorSpace;
        break;
      }
    if (sc->format_ != VK_FORMAT_UNDEFINED) break;
  }
  if (sc->format_ == VK_FORMAT_UNDEFINED) {
    sc->format_ = formats[0].format;
    sc->colorSpace_ = formats[0].colorSpace;
  }

  // Non-blocking present so pacing is ours (DwmFlush), never a driver vsync spin: MAILBOX, then IMMEDIATE,
  // then FIFO (always available) as the fallback.
  uint32_t nm = 0;
  vkGetPhysicalDeviceSurfacePresentModesKHR(pd, sc->surface_, &nm, nullptr);
  std::vector<VkPresentModeKHR> modes(nm);
  vkGetPhysicalDeviceSurfacePresentModesKHR(pd, sc->surface_, &nm, modes.data());
  sc->presentMode_ = VK_PRESENT_MODE_FIFO_KHR;
  std::vector<VkPresentModeKHR> order = {VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR};
  // PQ_PRESENT_MODE=fifo|immediate|mailbox forces a mode for A/B measurements (like PQ Meter's PQ_SWAP).
  if (const char* env = std::getenv("PQ_PRESENT_MODE")) {
    const std::string m = env;
    if (m == "fifo") order.clear();
    if (m == "immediate") order = {VK_PRESENT_MODE_IMMEDIATE_KHR};
    if (m == "mailbox") order = {VK_PRESENT_MODE_MAILBOX_KHR};
  }
  for (VkPresentModeKHR want : order) {
    if (std::find(modes.begin(), modes.end(), want) != modes.end()) {
      sc->presentMode_ = want;
      break;
    }
  }

  const VkDevice dev = gpu.device();
  VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  pci.queueFamilyIndex = gpu.queueFamily();
  if (VkResult e = vkCreateCommandPool(dev, &pci, nullptr, &sc->pool_); e != VK_SUCCESS) return vkError("vkCreateCommandPool", e);
  VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  cai.commandPool = sc->pool_;
  cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  cai.commandBufferCount = framesInFlight;
  if (VkResult e = vkAllocateCommandBuffers(dev, &cai, sc->cmd_); e != VK_SUCCESS) return vkError("vkAllocateCommandBuffers", e);
  for (uint32_t i = 0; i < framesInFlight; ++i) {
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    if (VkResult e = vkCreateFence(dev, &fci, nullptr, &sc->inFlight_[i]); e != VK_SUCCESS) return vkError("vkCreateFence", e);
    VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    if (VkResult e = vkCreateSemaphore(dev, &sci, nullptr, &sc->acquired_[i]); e != VK_SUCCESS) return vkError("vkCreateSemaphore", e);
  }
  sc->dirty_ = true;  // the first beginFrame creates the swapchain at the then-current size
  return sc;
}

Swapchain::~Swapchain() {
  if (!gpu_) return;
  const VkDevice dev = gpu_->device();
  vkDeviceWaitIdle(dev);
  destroyImages();
  if (swapchain_) vkDestroySwapchainKHR(dev, swapchain_, nullptr);
  for (uint32_t i = 0; i < kMaxSlots; ++i) {
    if (inFlight_[i]) vkDestroyFence(dev, inFlight_[i], nullptr);
    if (acquired_[i]) vkDestroySemaphore(dev, acquired_[i], nullptr);
  }
  if (pool_) vkDestroyCommandPool(dev, pool_, nullptr);
  if (surface_) vkDestroySurfaceKHR(gpu_->instance(), surface_, nullptr);
}

void Swapchain::destroyImages() noexcept {
  const VkDevice dev = gpu_->device();
  for (VkImageView v : views_) vkDestroyImageView(dev, v, nullptr);
  for (VkSemaphore s : renderDone_) vkDestroySemaphore(dev, s, nullptr);
  views_.clear();
  renderDone_.clear();
  images_.clear();
  if (persistentView_) vkDestroyImageView(dev, persistentView_, nullptr);
  if (persistent_) vmaDestroyImage(gpu_->allocator(), persistent_, persistentAlloc_);
  persistentView_ = VK_NULL_HANDLE;
  persistent_ = VK_NULL_HANDLE;
  persistentAlloc_ = nullptr;
  preserved_ = false;
}

Status Swapchain::createPersistent() {
  VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ici.imageType = VK_IMAGE_TYPE_2D;
  ici.format = format_;
  ici.extent = {extent_.width, extent_.height, 1};
  ici.mipLevels = 1;
  ici.arrayLayers = 1;
  ici.samples = VK_SAMPLE_COUNT_1_BIT;
  ici.tiling = VK_IMAGE_TILING_OPTIMAL;
  ici.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  VmaAllocationCreateInfo aci{};
  aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
  if (VkResult e = vmaCreateImage(gpu_->allocator(), &ici, &aci, &persistent_, &persistentAlloc_, nullptr); e != VK_SUCCESS)
    return vkError("vmaCreateImage(persistent target)", e);
  VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vci.image = persistent_;
  vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
  vci.format = format_;
  vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  if (VkResult e = vkCreateImageView(gpu_->device(), &vci, nullptr, &persistentView_); e != VK_SUCCESS)
    return vkError("vkCreateImageView(persistent target)", e);
  preserved_ = false;  // new contents: the next frame must be full
  return Ok{};
}

Status Swapchain::recreate(VkExtent2D extent) {
  const VkDevice dev = gpu_->device();
  vkDeviceWaitIdle(dev);  // resize is rare: simplest correct way to retire the old images and semaphores
  VkSurfaceCapabilitiesKHR caps;
  vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu_->physicalDevice(), surface_, &caps);
  uint32_t count = caps.minImageCount + 1;
  if (caps.maxImageCount) count = std::min(count, caps.maxImageCount);

  VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
  ci.surface = surface_;
  ci.minImageCount = count;
  ci.imageFormat = format_;
  ci.imageColorSpace = colorSpace_;
  ci.imageExtent = extent;
  ci.imageArrayLayers = 1;
  // Frames reach the swapchain image by a copy from the persistent target (T0.7-fix1).
  if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT))
    return Error{ErrorCode::Unsupported, "swapchain images cannot be transfer destinations", {}};
  ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
  ci.preTransform = (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                                                                                       : caps.currentTransform;
  ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
  if (!(caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR))
    for (VkCompositeAlphaFlagBitsKHR a : {VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR, VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
                                          VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR})
      if (caps.supportedCompositeAlpha & a) {
        ci.compositeAlpha = a;
        break;
      }
  ci.presentMode = presentMode_;
  ci.clipped = VK_TRUE;
  ci.oldSwapchain = swapchain_;
  VkSwapchainKHR next = VK_NULL_HANDLE;
  if (VkResult e = vkCreateSwapchainKHR(dev, &ci, nullptr, &next); e != VK_SUCCESS) return vkError("vkCreateSwapchainKHR", e);
  destroyImages();
  if (swapchain_) vkDestroySwapchainKHR(dev, swapchain_, nullptr);
  swapchain_ = next;
  extent_ = extent;

  uint32_t n = 0;
  vkGetSwapchainImagesKHR(dev, swapchain_, &n, nullptr);
  images_.resize(n);
  vkGetSwapchainImagesKHR(dev, swapchain_, &n, images_.data());
  views_.resize(n, VK_NULL_HANDLE);
  renderDone_.resize(n, VK_NULL_HANDLE);
  for (uint32_t i = 0; i < n; ++i) {
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = images_[i];
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = format_;
    vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (VkResult e = vkCreateImageView(dev, &vci, nullptr, &views_[i]); e != VK_SUCCESS) return vkError("vkCreateImageView", e);
    VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    if (VkResult e = vkCreateSemaphore(dev, &sci, nullptr, &renderDone_[i]); e != VK_SUCCESS) return vkError("vkCreateSemaphore", e);
  }
  if (Status st = createPersistent(); !st) return st;
  dirty_ = false;
  ++recreateCount_;
  return Ok{};
}

Result<Swapchain::FrameStatus> Swapchain::beginFrame(VkExtent2D& extent) {
  if (frameOpen_) return Error{ErrorCode::InvalidArgument, "beginFrame called twice without endFrame", {}};
  if (window_->minimized()) return FrameStatus::Skipped;
  const VkDevice dev = gpu_->device();

  for (int attempt = 0; attempt < 2; ++attempt) {
    // M0 review L11: the surface capabilities are a driver round trip, so they are queried only when the window's
    // pixel size changed since the last query (a cheap window-system read that also sees resizes whose events
    // were not pumped yet), the swapchain went out of date / suboptimal, or there is none yet.
    uint32_t pw = 0, ph = 0;
    window_->pixelSize(pw, ph);
    if (dirty_ || !swapchain_ || pw != queriedPixelW_ || ph != queriedPixelH_) {
      VkSurfaceCapabilitiesKHR caps;
      ++surfaceQueries_;
      if (VkResult e = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu_->physicalDevice(), surface_, &caps); e != VK_SUCCESS)
        return vkError("vkGetPhysicalDeviceSurfaceCapabilitiesKHR", e);
      VkExtent2D want = caps.currentExtent;
      if (want.width == UINT32_MAX)  // surface size is defined by the swapchain: use the window's
        want = {std::clamp(pw, caps.minImageExtent.width, caps.maxImageExtent.width),
                std::clamp(ph, caps.minImageExtent.height, caps.maxImageExtent.height)};
      if (want.width == 0 || want.height == 0) return FrameStatus::Skipped;  // queried again next time (no swapchain change)
      if (dirty_ || !swapchain_ || want.width != extent_.width || want.height != extent_.height) {
        if (Status s = recreate(want); !s) return std::move(s).error();
      }
      queriedPixelW_ = pw;
      queriedPixelH_ = ph;
    }

    if (VkResult e = vkWaitForFences(dev, 1, &inFlight_[slot_], VK_TRUE, UINT64_MAX); e != VK_SUCCESS)
      return vkError("vkWaitForFences", e);
    if (profiling_ && profiler_->read(slot_, lastStats_)) {  // that slot's previous frame has finished
      profiler_->forget(slot_);  // counted once, even when this frame is skipped and the slot read again
      if (lastStats_.hasTimes) {
        ++gpuTotals_.frames;
        gpuTotals_.drawMs += lastStats_.drawMs;
        gpuTotals_.copyMs += lastStats_.copyMs;
        gpuTotals_.fragments += lastStats_.fragments;
      }
    }
    const VkResult r = vkAcquireNextImageKHR(dev, swapchain_, UINT64_MAX, acquired_[slot_], VK_NULL_HANDLE, &imageIndex_);
    if (r == VK_ERROR_OUT_OF_DATE_KHR) {
      dirty_ = true;  // retry once with a fresh swapchain
      continue;
    }
    if (r == VK_SUBOPTIMAL_KHR) {
      dirty_ = true;  // usable this frame; recreate next time
    } else if (r != VK_SUCCESS) {
      return vkError("vkAcquireNextImageKHR", r);
    }
    frameOpen_ = true;
    extent = extent_;
    return FrameStatus::Ready;
  }
  return FrameStatus::Skipped;  // still out of date after a recreate (mid-resize): try again next event
}

Status Swapchain::setProfiling(bool on) {
  if (on && !profiler_) {
    auto p = GpuProfiler::create(*gpu_, framesInFlight_);
    if (!p) return std::move(p).error();
    profiler_ = std::move(*p);
  }
  profiling_ = on;
  return Ok{};
}

Status Swapchain::endFrame(Renderer& renderer, const DrawList& dl, Rgba clear) {
  const DrawLayer layer{&dl, kTransientLayer, 0};
  FrameDesc f;
  f.layers = std::span<const DrawLayer>(&layer, 1);
  f.clear = clear;
  return endFrame(renderer, f);
}

Status Swapchain::endFrame(Renderer& renderer, const FrameDesc& frame) {
  if (!frameOpen_) return Error{ErrorCode::InvalidArgument, "endFrame without a successful beginFrame", {}};
  frameOpen_ = false;
  if (renderer.colorFormat() != format_ || renderer.framesInFlight() < framesInFlight_)
    return Error{ErrorCode::InvalidArgument, "renderer format / frame slots do not match the swapchain", {}};
  if (frame.layers.empty()) return Error{ErrorCode::InvalidArgument, "frame without layers", {}};
  for (const DrawLayer& l : frame.layers)
    if (!l.list || l.list->targetWidth() != extent_.width || l.list->targetHeight() != extent_.height)
      return Error{ErrorCode::InvalidArgument, "draw list size does not match the swapchain extent", {}};
  if (frame.lit() && (frame.lights->targetWidth() != extent_.width || frame.lights->targetHeight() != extent_.height))
    return Error{ErrorCode::InvalidArgument, "the lights' size does not match the swapchain extent", {}};
  const bool partial = !frame.full;
  if (partial && !preserved_) return Error{ErrorCode::InvalidArgument, "partial frame without a preserved image", {}};
  // Render area of a partial frame: the bounding box of its damage inside the target (nothing → no pass).
  ClipRect area{0, 0, static_cast<int32_t>(extent_.width), static_cast<int32_t>(extent_.height)};
  if (partial) {
    ClipRect b{INT32_MAX, INT32_MAX, INT32_MIN, INT32_MIN};
    for (const ClipRect& d : frame.damage) {
      const ClipRect c{std::max(d.x0, 0), std::max(d.y0, 0), std::min(d.x1, area.x1), std::min(d.y1, area.y1)};
      if (c.x1 <= c.x0 || c.y1 <= c.y0) continue;
      b = {std::min(b.x0, c.x0), std::min(b.y0, c.y0), std::max(b.x1, c.x1), std::max(b.y1, c.y1)};
    }
    area = b;
  }
  const bool render = area.x1 > area.x0 && area.y1 > area.y0;
  const VkDevice dev = gpu_->device();
  if (Status s = renderer.upload(slot_, frame); !s) return s;

  VkCommandBuffer cb = cmd_[slot_];
  vkResetCommandBuffer(cb, 0);
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(cb, &bi);
  if (profiling_) {
    profiler_->begin(cb, slot_);
  } else if (profiler_) {
    profiler_->forget(slot_);  // this slot's queries hold an older frame's results
  }
  renderer.recordTransfers(cb, slot_);  // texture / glyph uploads of this frame, ahead of the render pass

  VkImageMemoryBarrier2 pb{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
  pb.srcQueueFamilyIndex = pb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  pb.image = persistent_;
  pb.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  VkDependencyInfo pdi{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
  pdi.imageMemoryBarrierCount = 1;
  pdi.pImageMemoryBarriers = &pb;
  if (render) {
    // The previous frame's copy-out read the image (write-after-read). A partial frame keeps its contents.
    pb.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    pb.srcAccessMask = VK_ACCESS_2_NONE;
    pb.dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    pb.dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | (partial ? VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT : 0);
    pb.oldLayout = partial ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
    pb.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    vkCmdPipelineBarrier2(cb, &pdi);

    VkRenderingAttachmentInfo att{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    att.imageView = persistentView_;
    att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    att.loadOp = partial ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.clearValue.color = {{redOf(frame.clear) / 255.0f, greenOf(frame.clear) / 255.0f, blueOf(frame.clear) / 255.0f,
                             alphaOf(frame.clear) / 255.0f}};
    VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea = {{area.x0, area.y0}, {static_cast<uint32_t>(area.x1 - area.x0), static_cast<uint32_t>(area.y1 - area.y0)}};
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &att;
    vkCmdBeginRendering(cb, &ri);
    renderer.record(cb, slot_, frame);
    vkCmdEndRendering(cb);

    pb.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    pb.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    pb.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    pb.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
    pb.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    pb.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    vkCmdPipelineBarrier2(cb, &pdi);
  }
  if (profiling_) profiler_->drawn(cb, slot_);

  // Persistent image → the acquired swapchain image (whose old contents are discarded), then present.
  VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
  b.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;  // chained to the acquire semaphore wait (COPY stage)
  b.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
  b.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
  b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.image = images_[imageIndex_];
  b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
  di.imageMemoryBarrierCount = 1;
  di.pImageMemoryBarriers = &b;
  vkCmdPipelineBarrier2(cb, &di);
  VkImageCopy region{};
  region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.extent = {extent_.width, extent_.height, 1};
  vkCmdCopyImage(cb, persistent_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, images_[imageIndex_], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                 &region);
  b.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
  b.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
  b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  if (frame.lit()) {  // PL.1: on this image alone: the persistent one stays without them
    b.dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    b.dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT;
    b.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    vkCmdPipelineBarrier2(cb, &di);
    VkRenderingAttachmentInfo att{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    att.imageView = views_[imageIndex_];
    att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea = {{0, 0}, extent_};
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &att;
    vkCmdBeginRendering(cb, &ri);
    renderer.recordLights(cb, slot_, frame);
    vkCmdEndRendering(cb);
    b.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    b.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  }
  b.dstStageMask = VK_PIPELINE_STAGE_2_NONE;
  b.dstAccessMask = VK_ACCESS_2_NONE;
  b.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
  vkCmdPipelineBarrier2(cb, &di);
  if (profiling_) profiler_->end(cb, slot_);
  vkEndCommandBuffer(cb);

  VkSemaphoreSubmitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
  wait.semaphore = acquired_[slot_];
  wait.stageMask = VK_PIPELINE_STAGE_2_COPY_BIT;  // only the copy-out touches the swapchain image
  VkSemaphoreSubmitInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
  signal.semaphore = renderDone_[imageIndex_];
  signal.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
  cbi.commandBuffer = cb;
  VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
  si.pNext = renderer.submitChain(slot_);  // VP.6: shared textures' keyed mutexes
  si.waitSemaphoreInfoCount = 1;
  si.pWaitSemaphoreInfos = &wait;
  si.commandBufferInfoCount = 1;
  si.pCommandBufferInfos = &cbi;
  si.signalSemaphoreInfoCount = 1;
  si.pSignalSemaphoreInfos = &signal;
  vkResetFences(dev, 1, &inFlight_[slot_]);  // only now: an aborted frame must leave the fence signalled
  if (VkResult e = vkQueueSubmit2(gpu_->queue(), 1, &si, inFlight_[slot_]); e != VK_SUCCESS) return vkError("vkQueueSubmit2", e);
  preserved_ = true;  // the persistent image now holds this frame (submitted work is ordered on the queue)

  VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
  pi.waitSemaphoreCount = 1;
  pi.pWaitSemaphores = &renderDone_[imageIndex_];
  pi.swapchainCount = 1;
  pi.pSwapchains = &swapchain_;
  pi.pImageIndices = &imageIndex_;
  const VkResult r = vkQueuePresentKHR(gpu_->queue(), &pi);
  slot_ = (slot_ + 1) % framesInFlight_;
  if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) {
    dirty_ = true;
  } else if (r != VK_SUCCESS) {
    return vkError("vkQueuePresentKHR", r);
  }
  return Ok{};
}

Result<Image> Swapchain::readLastFrame() {
  if (frameOpen_) return Error{ErrorCode::InvalidArgument, "readLastFrame inside a frame", {}};
  if (!preserved_ || !persistent_ || extent_.width == 0 || extent_.height == 0)
    return Error{ErrorCode::InvalidArgument, "readLastFrame: no frame has been presented at this size", {}};
  const VkDevice dev = gpu_->device();
  // The frames in flight finish first: the persistent image then holds the last submitted frame, in
  // TRANSFER_SRC_OPTIMAL (where every frame leaves it), and no command buffer of ours still uses it.
  if (VkResult e = vkWaitForFences(dev, framesInFlight_, inFlight_, VK_TRUE, UINT64_MAX); e != VK_SUCCESS)
    return vkError("vkWaitForFences(readLastFrame)", e);
  const uint32_t w = extent_.width, h = extent_.height;
  VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bci.size = VkDeviceSize(w) * h * 4;
  bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  VmaAllocationCreateInfo rci{};
  rci.usage = VMA_MEMORY_USAGE_AUTO;
  rci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;  // cached for CPU reads
  VkBuffer buffer = VK_NULL_HANDLE;
  VmaAllocation alloc = nullptr;
  VmaAllocationInfo info{};
  if (VkResult e = vmaCreateBuffer(gpu_->allocator(), &bci, &rci, &buffer, &alloc, &info); e != VK_SUCCESS)
    return vkError("vmaCreateBuffer(frame readback)", e);
  const VkImage image = persistent_;
  Status s = gpu_->submitAndWait([&](VkCommandBuffer cb) {
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {w, h, 1};
    vkCmdCopyImageToBuffer(cb, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &region);
    VkBufferMemoryBarrier2 bb{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
    bb.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    bb.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    bb.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    bb.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    bb.srcQueueFamilyIndex = bb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    bb.buffer = buffer;
    bb.size = VK_WHOLE_SIZE;
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.bufferMemoryBarrierCount = 1;
    di.pBufferMemoryBarriers = &bb;
    vkCmdPipelineBarrier2(cb, &di);
  });
  if (!s) {
    vmaDestroyBuffer(gpu_->allocator(), buffer, alloc);
    return std::move(s).error();
  }
  vmaInvalidateAllocation(gpu_->allocator(), alloc, 0, VK_WHOLE_SIZE);
  Image img;
  img.width = w;
  img.height = h;
  img.rgba.resize(size_t(w) * h * 4);
  const auto* src = static_cast<const uint8_t*>(info.pMappedData);
  const bool bgra = format_ == VK_FORMAT_B8G8R8A8_UNORM || format_ == VK_FORMAT_B8G8R8A8_SRGB;
  uint8_t* dst = img.rgba.data();
  for (size_t i = 0, n = size_t(w) * h; i < n; ++i, src += 4, dst += 4) {
    dst[0] = bgra ? src[2] : src[0];
    dst[1] = src[1];
    dst[2] = bgra ? src[0] : src[2];
    dst[3] = 255;  // the window is opaque (VK_COMPOSITE_ALPHA_OPAQUE): what blending left in alpha is not shown
  }
  vmaDestroyBuffer(gpu_->allocator(), buffer, alloc);
  return img;
}

}  // namespace pq::ui
