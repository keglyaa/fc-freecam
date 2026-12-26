// fc freecam для Minecraft Bedrock 1.26.70.3 (arm64-v8a), LeviLauncher.
// Сигнатуры и смещения пакетов: QYCottage/BedrockTools (сделаны под 1.26.71).
// Идея с DebugCameraIsActiveComponent: indpriyanshuraj/Freecam-mcpe-test.
#include <link.h>
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

#include <entt/entt.hpp>
#include <pl/Mod.hpp>
#include <pl/memory/Hook.hpp>
#include <pl/memory/Signature.hpp>

enum class EntityId : std::uint32_t {};
struct EntityIdTraits {
    using value_type = EntityId;
    using entity_type = std::uint32_t;
    using version_type = std::uint16_t;
    static constexpr entity_type entity_mask = 0x3FFFF;
    static constexpr entity_type version_mask = 0x3FFF;
};
namespace entt::internal {
template <> struct entt_traits<::EntityId> : ::EntityIdTraits {};
}
struct DebugCameraIsActiveComponent {};
static_assert(entt::type_hash<DebugCameraIsActiveComponent>::value() == 0x25D8BF40u);

namespace {

constexpr const char* kModule = "libminecraftpe.so";
constexpr std::uint8_t kBuildId[] = {0xc4,0x9c,0xfa,0x3e,0x05,0x86,0x91,0x04,0xc8,0x91,
                                     0x54,0x06,0xb8,0x86,0x59,0x45,0xb9,0xd9,0xc8,0xa7};

constexpr std::string_view kUpdateSig = "59 D0 3B D5 ? ? ? 52 F5 03 02 2A 28 17 40 F9 F4 03 01 2A F3 03 00 AA";
constexpr std::ptrdiff_t kUpdateSigOffset = -36;
constexpr std::string_view kLocalPlayerSig = "? ? ? D1 ? ? ? A9 ? ? ? F9 ? ? ? 91 53 D0 3B D5 E8 03 00 AA ? ? ? 91 ? ? ? F9 ? ? ? 91 ? ? ? F8 ? ? ? ? ? ? ? 91 ? ? ? ? ? ? ? 36 ? ? ? 91 ? ? ? 52 ? ? ? ? ? ? ? ? E0 03 1F AA ? ? ? F9 ? ? ? F8 1F 01 09 EB ? ? ? 54 ? ? ? A9 ? ? ? F9 ? ? ? 91 C0 03 5F D6 ? ? ? ? C0 03 5F D6 C0 03 5F D6 ? ? ? A9 ? ? ? F9";
constexpr std::string_view kSendSig = "? ? ? A9 ? ? ? A9 ? ? ? A9 FD 03 00 91 ? ? ? D1 54 D0 3B D5 F3 03 01 AA ? ? ? F9 ? ? ? F8 ? ? ? 39";

constexpr std::size_t kEntityContext = 0x08;   // Actor::mEntityContext
constexpr std::size_t kPayload = 0x30;         // Packet::Size
constexpr std::size_t kTextMessage = 0x78;     // AuthorAndMessage::mMessage
constexpr std::size_t kTextVariant = 0x98;
constexpr int kTextPacketId = 0x09;

using UpdateFn = bool (*)(void*, bool, bool);
using GetPlayerFn = void* (*)(void*);
using SendFn = void (*)(void*, void*);
using Registry = entt::basic_registry<EntityId>;

UpdateFn gUpdate = nullptr;
SendFn gSend = nullptr;
GetPlayerFn gGetPlayer = nullptr;
std::atomic_bool gWanted{false};
Registry* gOwned = nullptr; // трогается только из потока обновления клиента

bool isTargetBuild() {
    bool ok = false;
    dl_iterate_phdr([](dl_phdr_info* info, std::size_t, void* out) {
        if (!info->dlpi_name || !std::strstr(info->dlpi_name, kModule)) return 0;
        for (int i = 0; i < info->dlpi_phnum; ++i) {
            const auto& ph = info->dlpi_phdr[i];
            if (ph.p_type != PT_NOTE) continue;
            auto* p = reinterpret_cast<const std::uint8_t*>(info->dlpi_addr + ph.p_vaddr);
            auto* end = p + ph.p_memsz;
            while (p + 12 <= end) {
                std::uint32_t h[3];
                std::memcpy(h, p, 12);
                const auto* desc = p + 12 + ((h[0] + 3u) & ~3u);
                if (desc + h[1] > end) break;
                if (h[2] == 3 && h[1] == sizeof(kBuildId) && !std::memcmp(desc, kBuildId, sizeof(kBuildId))) {
                    *static_cast<bool*>(out) = true;
                    return 1;
                }
                p = desc + ((h[1] + 3u) & ~3u);
            }
        }
        return 1;
    }, &ok);
    return ok;
}

bool isFcMessage(void* packet) {
    auto** vtable = *reinterpret_cast<void***>(packet);
    auto getId = reinterpret_cast<int (*)(const void*)>(vtable[2]);
    if (getId(packet) != kTextPacketId) return false;
    auto* payload = static_cast<std::byte*>(packet) + kPayload;
    if (*reinterpret_cast<std::uint32_t*>(payload + kTextVariant) != 1) return false;
    std::string_view text = *reinterpret_cast<std::string*>(payload + kTextMessage);
    while (!text.empty() && text.front() == ' ') text.remove_prefix(1);
    while (!text.empty() && text.back() == ' ') text.remove_suffix(1);
    return text == "fc" || text == "FC" || text == "Fc";
}

void sendDetour(void* sender, void* packet) {
    if (packet && isFcMessage(packet)) {
        gWanted.store(!gWanted.load());
        return; // пакет не уходит: ни в чат, ни в консоль сервера
    }
    gSend(sender, packet);
}

void applyCamera(void* client) {
    void* player = gGetPlayer(client);
    if (!player) { // вышли из мира: всё сбрасываем
        gWanted.store(false);
        gOwned = nullptr;
        return;
    }
    auto* registry = *reinterpret_cast<Registry**>(static_cast<std::byte*>(player) + kEntityContext + 0x08);
    if (!registry) return;
    if (gOwned && gOwned != registry) { // другой мир
        gOwned = nullptr;
        gWanted.store(false);
    }
    const bool wanted = gWanted.load();
    if (wanted && !gOwned && !registry->ctx().contains<DebugCameraIsActiveComponent>()) {
        registry->ctx().emplace<DebugCameraIsActiveComponent>();
        gOwned = registry;
    } else if (!wanted && gOwned) {
        registry->ctx().erase<DebugCameraIsActiveComponent>();
        gOwned = nullptr;
    }
}

bool updateDetour(void* client, bool a, bool b) {
    if (client) applyCamera(client);
    return gUpdate(client, a, b);
}

class FcFreecam {
public:
    static FcFreecam& instance() {
        static FcFreecam value;
        return value;
    }
    FcFreecam() : mSelf(*ll::mod::NativeMod::current()) {}
    bool load() { return true; }

    bool enable() {
        auto& log = mSelf.getLogger();
        if (!isTargetBuild()) {
            log.error("Нужна сборка 1.26.70.3, хуки не установлены");
            return false;
        }
        auto update = pl::memory::resolveSignature(kUpdateSig, kModule);
        auto player = pl::memory::resolveSignature(kLocalPlayerSig, kModule);
        auto send = pl::memory::resolveSignature(kSendSig, kModule);
        if (!update || !player || !send) {
            log.error("Сигнатуры не найдены: update={} player={} send={}", update != 0, player != 0, send != 0);
            return false;
        }
        gGetPlayer = reinterpret_cast<GetPlayerFn>(player);
        mUpdate = pl::memory::HookHandle(reinterpret_cast<void*>(update + kUpdateSigOffset),
            reinterpret_cast<void*>(&updateDetour), reinterpret_cast<void**>(&gUpdate));
        mSend = pl::memory::HookHandle(reinterpret_cast<void*>(send),
            reinterpret_cast<void*>(&sendDetour), reinterpret_cast<void**>(&gSend));
        if (!mUpdate.installed() || !mSend.installed()) {
            disable();
            return false;
        }
        log.info("fc freecam готов");
        return true;
    }

    bool disable() {
        gWanted.store(false);
        mSend.reset();
        // хук обновления остаётся до unload, чтобы он сам выключил камеру
        return true;
    }
    bool unload() {
        disable();
        mUpdate.reset();
        return true;
    }

private:
    ll::mod::NativeMod& mSelf;
    pl::memory::HookHandle mUpdate{}, mSend{};
};

} // namespace

PL_REGISTER_MOD(FcFreecam, FcFreecam::instance());
