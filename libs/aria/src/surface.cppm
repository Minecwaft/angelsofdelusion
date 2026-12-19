// Destroy the surface before its window and device.
export module aria:surface;
import std;
import hoshino;
import :types;
import :device;

export namespace aria {
enum class present_mode : std::uint8_t { fifo, mailbox, immediate };

struct surface_config {
    present_mode mode = present_mode::fifo; // falls back to fifo when the surface lacks it
    bool srgb = true;                       // prefer bgra8_srgb, otherwise bgra8_unorm
    unsigned latency = 1;                   // with present wait: presents in flight before acquire waits, >= 1
    std::uint64_t present_timeout_ns = 100'000'000; // zero disables present wait for external pacing
};

struct surface_status {
    std::uint32_t width{}, height{};
    format pixels{};
    present_mode mode{}; // the mode in effect
    unsigned images{};
    bool recycles{}; // swapchain maintenance1: present fences and mode switches
    bool paced{};    // present id and present wait
    std::uint64_t rebuilds{}, presents{};
    std::uint64_t suboptimal{}, out_of_date{}; // results from acquire and present that asked for a rebuild
};

class surface {
public:
    struct state;
    // Startup or a window change: creates the Vulkan surface and its first swapchain.
    static result<surface> create(device &gpu, hoshino::surface_handles window,
                                  const surface_config &config = {}) noexcept;
    surface(surface &&) noexcept;
    surface &operator=(surface &&) noexcept;
    // Waits for the GPU and presentation to finish with the swapchain. Destroy before the device.
    ~surface();

    // A minimized window yields a null image. Present still submits the commands.
    result<image_handle> acquire(recorder &commands) noexcept;
    // Ends the frame: transitions the acquired image for presentation, submits `commands` and presents.
    result<ticket> present(recorder &&commands) noexcept;
    // Takes effect at the next present, or the next acquire when a new swapchain is needed.
    bool supports(present_mode) const noexcept;
    void set_mode(present_mode) noexcept;
    // A hint after a window resize: the next acquire checks the size and rebuilds.
    void resized() noexcept;
    surface_status status() const noexcept;

private:
    friend class recorder;
    explicit surface(std::unique_ptr<state>) noexcept;
    std::unique_ptr<state> s;
};
}
