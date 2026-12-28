#include <qkvm/core/left_down.h>

#include <algorithm>

namespace qkvm::core {

namespace {

// Whether a key's keysym is a character's. X's last page is the keys that have a name and type none (Shift, Ctrl, F5,
// the arrows, Return), but for the keypad's space, its signs and its digits; and AltGr is on a page of its own. Any
// other is taken for a character, one this program never heard of among them. (The web's list is this one.)
bool typesACharacter(std::uint32_t keysym)
{
    if (keysym == 0xFE03) { // ISO_Level3_Shift
        return false;
    }
    if (keysym < 0xFF00 || keysym > 0xFFFF) {
        return true;
    }
    return keysym == 0xFF80 || (keysym >= 0xFFAA && keysym <= 0xFFAF) || (keysym >= 0xFFB0 && keysym <= 0xFFB9) ||
           keysym == 0xFFBD; // KP_Space, KP_Multiply to KP_Divide, KP_0 to KP_9, KP_Equal
}

} // namespace

LeftDown::What LeftDown::of(const QByteArray& server) const
{
    What left = m_left;
    if (server != m_server) {
        std::erase_if(left.keys, typesACharacter);
    }
    return left;
}

LeftDown::What LeftDown::take(const QByteArray& server)
{
    What left = of(server);
    forget();
    return left;
}

void LeftDown::add(const QByteArray& server, std::span<const std::uint32_t> keys,
                   const std::optional<std::pair<int, int>>& pointer)
{
    if (keys.empty() && !pointer) {
        return;
    }
    m_left.keys = of(server).keys;
    m_server = server;
    for (const std::uint32_t keysym : keys) {
        std::erase(m_left.keys, keysym);
        m_left.keys.push_back(keysym);
    }
    if (pointer) {
        m_left.pointer = pointer;
    }
}

void LeftDown::forget()
{
    m_left = {};
    m_server.clear();
}

} // namespace qkvm::core
