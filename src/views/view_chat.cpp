#include "view_chat.h"
#include "../mesh_service.h"
#include "../bsp_papermono.h"
#include "../ui_engine.h"
#include "../epd_driver.h"
#include <algorithm>

namespace MonoMesh {

ChatMode ViewChat::s_mode = ChatMode::ConversationList;
std::string ViewChat::s_activeChannelPreset = "";
uint32_t ViewChat::s_activeTargetNode = 0;
int ViewChat::s_currentPage = 0;
int ViewChat::s_listPage = 1;
size_t ViewChat::s_lastMessageCount = 0;

void ViewChat::openDM(uint32_t nodeNum) {
    s_mode = ChatMode::DirectMessage;
    s_activeTargetNode = nodeNum;
    s_currentPage = 0;
    s_lastMessageCount = MeshService::getInstance().getDirectMessageCount(nodeNum);
    MeshService::getInstance().markDirectMessagesRead(nodeNum);
    UIEngine::getInstance().requestStatusBarRedraw();
    UIEngine::getInstance().requestFullRefresh();
}

void ViewChat::returnToList() {
    if (s_mode != ChatMode::ConversationList) {
        if (s_mode == ChatMode::ChannelChat) {
            MeshService::getInstance().markChannelMessagesRead(s_activeChannelPreset.c_str());
        } else if (s_mode == ChatMode::DirectMessage) {
            MeshService::getInstance().markDirectMessagesRead(s_activeTargetNode);
        }
        s_mode = ChatMode::ConversationList;
        s_currentPage = 0;
        s_lastMessageCount = MeshService::getInstance().getConversationMessageCount();
        UIEngine::getInstance().requestStatusBarRedraw();
        UIEngine::getInstance().requestFullRefresh();
    }
}

// Nav bar: tapping CHAT while this view is already on screen goes back to the conversation list
// (the same gesture the settings tab does with its category list).
bool ViewChat::resetToRoot() {
    if (s_mode == ChatMode::ConversationList) return false;
    returnToList();
    return true;
}

void ViewChat::onEnter() {
    if (s_mode == ChatMode::ChannelChat) {
        MeshService::getInstance().markChannelMessagesRead(s_activeChannelPreset.c_str());
        s_lastMessageCount = MeshService::getInstance().getBroadcastMessageCountForPreset(s_activeChannelPreset.c_str());
    } else if (s_mode == ChatMode::DirectMessage) {
        MeshService::getInstance().markDirectMessagesRead(s_activeTargetNode);
        s_lastMessageCount = MeshService::getInstance().getDirectMessageCount(s_activeTargetNode);
    } else {
        s_lastMessageCount = MeshService::getInstance().getConversationMessageCount();
    }
    UIEngine::getInstance().requestStatusBarRedraw();
}

void ViewChat::update() {
    size_t count = 0;
    uint32_t unread = 0;
    if (s_mode == ChatMode::ChannelChat) {
        count = MeshService::getInstance().getBroadcastMessageCountForPreset(s_activeChannelPreset.c_str());
        unread = MeshService::getInstance().getUnreadCountForChannel(s_activeChannelPreset.c_str());
    } else if (s_mode == ChatMode::DirectMessage) {
        count = MeshService::getInstance().getDirectMessageCount(s_activeTargetNode);
        unread = MeshService::getInstance().getUnreadCountForNode(s_activeTargetNode);
    } else {
        count = MeshService::getInstance().getConversationMessageCount();
    }

    // The count alone saturates at MAX_MESSAGES once the ring is full: also act while unread
    // messages remain, otherwise new arrivals in an open conversation are never marked as read.
    if (count != s_lastMessageCount || unread > 0) {
        s_lastMessageCount = count;
        if (s_mode == ChatMode::ChannelChat) {
            MeshService::getInstance().markChannelMessagesRead(s_activeChannelPreset.c_str());
            s_currentPage = 0;
            UIEngine::getInstance().requestStatusBarRedraw();
        } else if (s_mode == ChatMode::DirectMessage) {
            MeshService::getInstance().markDirectMessagesRead(s_activeTargetNode);
            s_currentPage = 0;
            UIEngine::getInstance().requestStatusBarRedraw();
        }
        if (!UIEngine::getInstance().isKeyboardOpen()) {
            UIEngine::getInstance().requestFullRefresh();
        }
    }
}

static void drawCheckmark(M5GFX& gfx, int x, int y, bool isDouble, uint16_t color) {
    auto drawOne = [&](int ox) {
        gfx.drawLine(ox, y + 4, ox + 3, y + 7, color);
        gfx.drawLine(ox, y + 5, ox + 3, y + 8, color);
        gfx.drawLine(ox + 3, y + 7, ox + 8, y + 1, color);
        gfx.drawLine(ox + 3, y + 8, ox + 8, y + 2, color);
    };

    if (isDouble) {
        drawOne(x);
        drawOne(x + 5);
    } else {
        drawOne(x);
    }
}

static void drawErrorIcon(M5GFX& gfx, int x, int y, uint16_t color) {
    gfx.fillCircle(x + 5, y + 5, 6, color);
    gfx.setTextColor(TFT_WHITE, color);
    gfx.setTextDatum(textdatum_t::middle_center);
    gfx.setTextSize(1);
    gfx.drawString("!", x + 5, y + 5);
}

// Chat bubbles and the compose box align with the conversation list cards.
static constexpr int CHAT_SIDE_MARGIN = 14;
static constexpr int COMPOSE_BOX_W = 480 - 2 * CHAT_SIDE_MARGIN;
static int composeTop() { return viewBottom() - 66; }

// ---------------------------------------------------------------- chat bubble geometry
// Bubbles are content sized (up to a max width) and aligned left for incoming, right for outgoing,
// so sender and receiver are obvious at a glance instead of two identical full-width boxes.
static constexpr int BUBBLE_MAX_W = 360;   // widest bubble: leaves a clear free side
static constexpr int BUBBLE_PAD_X = 12;    // text inset inside the bubble
static constexpr int BUBBLE_HEAD_Y = 7;    // sender / time row, from the bubble top
static constexpr int BUBBLE_TEXT_Y = 26;   // first text line, from the bubble top
static constexpr int BUBBLE_LINE_H = 20;   // size-2 wrapped line pitch
static constexpr int BUBBLE_GAP = 8;       // vertical gap between bubbles
// Size-2 GLCD glyphs are 12 px wide: characters that fit in the widest text area.
static constexpr size_t BUBBLE_LINE_CHARS = (BUBBLE_MAX_W - 2 * BUBBLE_PAD_X) / 12;
// Height cap for a single bubble (see wrapText): 32 + 10*20 = 232 px, well inside the 568 px page
// area, so pagination can always show at least one full bubble without touching the compose bar.
static constexpr size_t BUBBLE_MAX_LINES = 10;

static std::vector<std::string> wrapText(const char* text, size_t maxCharsPerLine = 31) {
    std::vector<std::string> lines;
    if (!text || *text == '\0') return lines;

    // One bubble must never be taller than the page: a 224 B message made of "a\n" pairs wraps to
    // 112 lines (2272 px), which would be drawn over the compose bar and would push every following
    // bubble off screen. Sanitize the bytes first (see sanitizeDisplayText) and cap the height at
    // BUBBLE_MAX_LINES, with "..." on the last line.
    char clean[256];
    sanitizeDisplayText(text, clean, sizeof(clean));
    if (clean[0] == '\0') {
        lines.push_back("");
        return lines;
    }

    std::string currentLine;
    const char* p = clean;

    while (*p) {
        while (*p == ' ') {
            if (!currentLine.empty()) {
                if (currentLine.length() + 1 <= maxCharsPerLine) {
                    currentLine += ' ';
                } else {
                    lines.push_back(currentLine);
                    currentLine.clear();
                }
            }
            p++;
        }
        if (*p == '\0') break;

        const char* wordStart = p;
        while (*p && *p != ' ' && *p != '\n') p++;
        size_t wordLen = p - wordStart;
        std::string wrd(wordStart, wordLen);

        if (currentLine.empty()) {
            if (wrd.length() <= maxCharsPerLine) {
                currentLine = wrd;
            } else {
                size_t offset = 0;
                while (offset < wrd.length()) {
                    size_t chunk = std::min(maxCharsPerLine, wrd.length() - offset);
                    lines.push_back(wrd.substr(offset, chunk));
                    offset += chunk;
                }
            }
        } else {
            if (currentLine.length() + wrd.length() <= maxCharsPerLine) {
                currentLine += wrd;
            } else {
                lines.push_back(currentLine);
                if (wrd.length() <= maxCharsPerLine) {
                    currentLine = wrd;
                } else {
                    size_t offset = 0;
                    while (offset < wrd.length()) {
                        size_t chunk = std::min(maxCharsPerLine, wrd.length() - offset);
                        if (offset + chunk == wrd.length()) {
                            currentLine = wrd.substr(offset, chunk);
                        } else {
                            lines.push_back(wrd.substr(offset, chunk));
                        }
                        offset += chunk;
                    }
                }
            }
        }

        if (*p == '\n') {
            if (!currentLine.empty()) {
                lines.push_back(currentLine);
                currentLine.clear();
            }
            p++;
        }
    }

    if (!currentLine.empty()) {
        lines.push_back(currentLine);
    }

    if (lines.empty()) lines.push_back("");
    if (lines.size() > BUBBLE_MAX_LINES) {
        lines.resize(BUBBLE_MAX_LINES);
        std::string& last = lines.back();
        if (maxCharsPerLine > 3 && last.size() > maxCharsPerLine - 3) {
            last.resize(maxCharsPerLine - 3);
            // resize() cuts on a byte boundary: do not leave a dangling UTF-8 lead byte, or the
            // following "..." is decoded as a continuation and renders as a garbage glyph.
            while (!last.empty() && ((unsigned char)last.back() & 0xC0) == 0x80) last.pop_back();
            if (!last.empty() && (unsigned char)last.back() >= 0xC0) last.pop_back();
        }
        last += "...";
    }
    return lines;
}

// Pack as many bubbles as fit between the view header and compose bar. Each bubble has a 32 px
// header and reserves 20 px per wrapped text line.
static std::vector<size_t> computeChatPageStarts(const std::vector<ChatMessage>& msgs) {
    const int top = viewBodyTop();
    const int bottom = composeTop() - 12;

    std::vector<size_t> starts;
    size_t i = 0;
    while (i < msgs.size()) {
        starts.push_back(i);
        int y = top;
        while (i < msgs.size()) {
            int boxH = 32 + (int)wrapText(msgs[i].text, BUBBLE_LINE_CHARS).size() * BUBBLE_LINE_H;
            if (y + boxH > bottom && y > top) break; // always show at least one bubble
            y += boxH + BUBBLE_GAP;
            ++i;
        }
    }
    if (starts.empty()) starts.push_back(0);
    return starts;
}

static std::string formatLastMessageTime(uint32_t nowUnix, uint32_t msgTimestamp, const char* msgTimeStr) {
    if (!msgTimeStr || !msgTimeStr[0] || strcmp(msgTimeStr, "--:--") == 0) {
        return "";
    }

    if (nowUnix > 1700000000UL && msgTimestamp > 1700000000UL) {
        // Compare calendar days in local time, not UTC (otherwise "today" breaks near midnight)
        const int32_t tzSecs = (int32_t)BSP::getInstance().getTimezoneOffset() * 3600;
        time_t nowT = (time_t)(nowUnix + tzSecs);
        time_t msgT = (time_t)(msgTimestamp + tzSecs);
        struct tm nowTm;
        struct tm msgTm;
        gmtime_r(&nowT, &nowTm);
        gmtime_r(&msgT, &msgTm);

        // Check if same calendar day ("in giornata")
        if (nowTm.tm_year == msgTm.tm_year &&
            nowTm.tm_mon == msgTm.tm_mon &&
            nowTm.tm_mday == msgTm.tm_mday) {
            return std::string(msgTimeStr);
        }

        int64_t diffSec = (int64_t)nowUnix - (int64_t)msgTimestamp;
        if (diffSec < 0) diffSec = 0;
        int days = (int)(diffSec / 86400LL);
        if (days == 0) days = 1;

        char buf[16];
        if (days < 7) {
            snprintf(buf, sizeof(buf), "%d D", days);
        } else if (days < 30) {
            int weeks = std::max(1, days / 7);
            snprintf(buf, sizeof(buf), "%d W", weeks);
        } else if (days < 365) {
            int months = std::max(1, days / 30);
            snprintf(buf, sizeof(buf), "%d M", months);
        } else {
            int years = std::max(1, days / 365);
            snprintf(buf, sizeof(buf), "%d Y", years);
        }
        return std::string(buf);
    }

    // Fallback if full date not available yet
    return std::string(msgTimeStr);
}

std::vector<ConvItem> ViewChat::getConversationList() const {
    const auto& mesh = MeshService::getInstance();
    std::vector<ConvItem> items;
    items.reserve(mesh.getSecondaryChannels().size() + mesh.getDirectMessages().size() + 1);

    const auto channelItem = [&](const char* label) -> ConvItem& {
        auto existing = std::find_if(items.begin(), items.end(), [label](const ConvItem& item) {
            return item.channelPreset == label;
        });
        if (existing != items.end()) return *existing;
        items.emplace_back(ConvItem{});
        auto& item = items.back();
        item.isChannel = true;
        item.channelPreset = label;
        return item;
    };
    const auto accumulate = [](ConvItem& item, const ChatMessage& message) {
        if (!message.isRead && !message.isOutgoing) ++item.unread;
        item.latestSeq = message.seq;
        item.lastTimestamp = message.timestamp;
        strncpy(item.timeStr, message.timeStr, sizeof(item.timeStr) - 1);
    };

    const char* primary = MeshService::getPresetName(mesh.getModemPreset());
    channelItem(primary);
    for (const auto& channel : mesh.getSecondaryChannels()) {
        if (channel.enabled) channelItem(channel.name);
    }
    for (const auto& message : mesh.getBroadcastMessages()) {
        accumulate(channelItem(message.channelPreset[0] ? message.channelPreset : primary), message);
    }

    const size_t firstDm = items.size();
    for (const auto& message : mesh.getDirectMessages()) {
        const uint32_t peer = message.isOutgoing ? message.toNode : message.fromNode;
        if (peer == mesh.getLocalNodeNum()) continue;
        auto existing = std::find_if(items.begin() + firstDm, items.end(), [peer](const ConvItem& item) {
            return item.nodeNum == peer;
        });
        if (existing == items.end()) {
            const auto* node = mesh.findNode(peer);
            if (!node) continue;
            items.emplace_back(ConvItem{});
            existing = items.end() - 1;
            existing->nodeNum = peer;
            existing->shortName = node->shortName[0] ? node->shortName : node->idStr;
            existing->lastHeard = node->lastHeard;
            existing->hasPublicKey = node->hasPublicKey;
            existing->keyVerified = node->keyVerified;
        }
        accumulate(*existing, message);
    }

    // Sort: most recent activity (highest latestSeq) first
    std::sort(items.begin(), items.end(), [](const ConvItem& a, const ConvItem& b) {
        if (a.latestSeq != b.latestSeq) {
            return a.latestSeq > b.latestSeq;
        }
        if (a.isChannel != b.isChannel) {
            return a.isChannel; // active channels before nodes without messages
        }
        if (!a.isChannel && !b.isChannel) {
            return a.lastHeard > b.lastHeard;
        }
        return a.channelPreset < b.channelPreset;
    });

    return items;
}

// Conversation list card geometry, shared by the draw and the touch path: 60 px cards with an 8 px
// gap (the same spacing as the mesh node list) and the same 452 px box length used everywhere else.
static constexpr int CONV_CARD_H = 60;
static constexpr int CONV_CARD_STEP = CONV_CARD_H + 8;

static size_t conversationPageSize() {
    return 1 + (viewBottom() - viewBodyTop() - CONV_CARD_H) / CONV_CARD_STEP;
}

void ViewChat::drawConversationList(M5GFX& gfx) {
    const int top = viewTop();
    gfx.fillRect(0, top, 480, viewHeight(), TFT_WHITE);

    auto items = getConversationList();

    const size_t pageSize = conversationPageSize();
    int totalPages = items.empty() ? 1 : (int)((items.size() + pageSize - 1) / pageSize);
    if (s_listPage < 1) s_listPage = 1;
    if (s_listPage > totalPages) s_listPage = totalPages;

    // Header (dot-screen bar, black text). The title is inset 3 px from the card edge (x 14):
    // with the 1 px card border the text at 14 looked glued to / slightly left of the list boxes.
    drawAppHeaderBackground(gfx, top);
    gfx.setTextColor(TFT_BLACK);
    gfx.setTextDatum(textdatum_t::middle_left);
    gfx.setTextSize(2);
    gfx.drawString("CHAT", 18, top + VIEW_HEADER_HEIGHT / 2);

    // Page indicator [P/N] on the top right
    char pageText[16];
    snprintf(pageText, sizeof(pageText), "[%d/%d]", s_listPage, totalPages);
    gfx.setTextDatum(textdatum_t::middle_right);
    gfx.drawString(pageText, 466, top + VIEW_HEADER_HEIGHT / 2);

    if (items.empty()) {
        gfx.setTextColor(TFT_BLACK, TFT_WHITE);
        gfx.setTextDatum(textdatum_t::middle_center);
        gfx.setTextSize(2);
        gfx.drawString("No conversations", 240, 320);
        return;
    }

    size_t startIdx = (size_t)(s_listPage - 1) * pageSize;
    size_t endIdx = std::min(startIdx + pageSize, items.size());

    int y = viewBodyTop();
    const uint32_t now = BSP::getInstance().getRtcUnix();
    for (size_t i = startIdx; i < endIdx; ++i) {
        const auto& it = items[i];
        const auto timeLabel = formatLastMessageTime(now, it.lastTimestamp, it.timeStr);
        int cardH = CONV_CARD_H;
        gfx.drawRoundRect(14, y, 452, cardH, 6, TFT_BLACK);
        gfx.fillRoundRect(16, y + 2, 448, cardH - 4, 4, TFT_WHITE);

        gfx.setTextColor(TFT_BLACK, TFT_WHITE);
        gfx.setTextDatum(textdatum_t::middle_left);
        gfx.setTextSize(2);

        char label[64];
        if (it.isChannel) {
            // The preset label can come from a saved-message row (hand-edited CSV/NVS): sanitize it
            // and keep it short enough not to reach the timestamp.
            char chName[20];
            sanitizeDisplayText(it.channelPreset.c_str(), chName, sizeof(chName));
            snprintf(label, sizeof(label), "PRIMARY CHANNEL %.12s", chName);
        } else {
            char dmName[20];
            sanitizeDisplayText(it.shortName.c_str(), dmName, sizeof(dmName));
            snprintf(label, sizeof(label), "%s", dmName[0] ? dmName : "(node)");
        }
        gfx.drawString(label, 26, y + cardH / 2);

        // PKI hint on DM rows: peers without a known key cannot receive our DMs
        if (!it.isChannel) {
            gfx.setTextSize(1);
            gfx.setTextDatum(textdatum_t::top_left);
            gfx.setTextColor(TFT_BLACK, TFT_WHITE);
            if (it.hasPublicKey) {
                gfx.drawString("PKI OK", 26, y + cardH - 16);
            } else {
                gfx.drawString("NO KEY", 26, y + cardH - 16);
            }
            gfx.setTextSize(2);
            gfx.setTextDatum(textdatum_t::middle_left);
        }

        // Top-bar style unread badge [N]: width follows the text (+ padding), right-aligned so a
        // 2-3 digit count can never spill out of the box or touch the timestamp. A crowded row
        // (long channel label) collapses the count to 9+ / 99+ instead of squeezing the timestamp.
        int timeX = 452;
        if (it.unread > 0) {
            char bStr[8];
            if (it.unread > 99) snprintf(bStr, sizeof(bStr), "99+");
            else snprintf(bStr, sizeof(bStr), "[%u]", (unsigned)it.unread);
            gfx.setTextSize(2);
            int bw = gfx.textWidth(bStr) + 12;
            const int timeW = (!timeLabel.empty()) ? gfx.textWidth(timeLabel.c_str()) : 0;
            const int labelEnd = 26 + gfx.textWidth(label);
            if (it.unread > 9 && labelEnd + 8 + timeW + 8 + bw > 456) {
                snprintf(bStr, sizeof(bStr), "9+");
                bw = gfx.textWidth(bStr) + 12;
            }
            const int bh = 26;
            const int bx = 456 - bw;
            const int by = y + (cardH - bh) / 2;
            gfx.fillRoundRect(bx, by, bw, bh, 4, TFT_BLACK);
            gfx.setTextColor(TFT_WHITE, TFT_BLACK);
            gfx.setTextDatum(textdatum_t::middle_center);
            gfx.drawString(bStr, bx + bw / 2, by + bh / 2);
            timeX = bx - 8;
        }

        // Timestamp / Relative elapsed time on the right
        if (!timeLabel.empty()) {
            gfx.setTextColor(TFT_BLACK, TFT_WHITE);
            gfx.setTextDatum(textdatum_t::middle_right);
            gfx.setTextSize(2);
            gfx.drawString(timeLabel.c_str(), timeX, y + cardH / 2);
        }

        y += CONV_CARD_STEP;
    }
}

void ViewChat::drawChatMessages(M5GFX& gfx) {
    const int top = viewTop();
    gfx.fillRect(0, top, 480, viewHeight(), TFT_WHITE);

    // Messages for active conversation
    std::vector<ChatMessage> msgs;
    if (s_mode == ChatMode::ChannelChat) {
        msgs = MeshService::getInstance().getBroadcastMessagesForPreset(s_activeChannelPreset.c_str());
    } else {
        msgs = MeshService::getInstance().getDirectMessages(s_activeTargetNode);
    }

    auto pageStarts = computeChatPageStarts(msgs);
    int totalPages = (int)pageStarts.size();
    if (s_currentPage < 1 || s_currentPage > totalPages) {
        s_currentPage = totalPages;
    }

    // Conversation header (dot-screen bar, black text)
    drawAppHeaderBackground(gfx, top);
    gfx.setTextColor(TFT_BLACK);
    gfx.setTextDatum(textdatum_t::middle_left);
    gfx.setTextSize(2);

    char headerText[64];
    if (s_mode == ChatMode::ChannelChat) {
        char chName[20];
        sanitizeDisplayText(s_activeChannelPreset.c_str(), chName, sizeof(chName));
        snprintf(headerText, sizeof(headerText), "PRIMARY CHANNEL %.16s", chName);
    } else {
        const MeshNode* n = MeshService::getInstance().findNode(s_activeTargetNode);
        char dmName[20];
        sanitizeDisplayText(n ? n->shortName : "", dmName, sizeof(dmName));
        snprintf(headerText, sizeof(headerText), "DM: %.16s", dmName[0] ? dmName : "NODE");
    }
    gfx.drawString(headerText, 18, top + VIEW_HEADER_HEIGHT / 2);

    // Page indicator [P/N] on the top right (aligned with the bubbles' right edge)
    char pageText[16];
    snprintf(pageText, sizeof(pageText), "[%d/%d]", s_currentPage, totalPages);
    gfx.setTextDatum(textdatum_t::middle_right);
    gfx.drawString(pageText, 466, top + VIEW_HEADER_HEIGHT / 2);

    if (msgs.empty()) {
        gfx.setTextColor(TFT_BLACK, TFT_WHITE);
        gfx.setTextDatum(textdatum_t::middle_center);
        gfx.setTextSize(2);
        gfx.drawString("No messages", 240, 300);
        gfx.drawString("Tap the bar below to write", 240, 330);
    } else {
        size_t startIdx = pageStarts[(size_t)(s_currentPage - 1)];
        size_t endIdx = (s_currentPage < totalPages) ? pageStarts[(size_t)s_currentPage] : msgs.size();

        int curY = viewBodyTop();
        for (size_t i = startIdx; i < endIdx; ++i) {
            const auto& msg = msgs[i];
            auto lines = wrapText(msg.text, BUBBLE_LINE_CHARS);
            int boxH = 32 + (int)lines.size() * BUBBLE_LINE_H;

            // Header left side: "YOU" for outgoing, sender (+ SNR on channels) for incoming.
            // senderShort comes from the peer's NodeInfo: sanitize it before drawing.
            char sender[12];
            sanitizeDisplayText(msg.senderShort, sender, sizeof(sender));
            if (sender[0] == '\0') snprintf(sender, sizeof(sender), "?");
            char headLeft[48];
            if (msg.isOutgoing) {
                snprintf(headLeft, sizeof(headLeft), "YOU");
            } else if (s_mode == ChatMode::ChannelChat) {
                snprintf(headLeft, sizeof(headLeft), "%s | SNR: %.0fdB", sender, msg.snr);
            } else {
                snprintf(headLeft, sizeof(headLeft), "%s", sender);
            }
            const char* timeStr = msg.timeStr[0] ? msg.timeStr : "--:--";

            // Content-sized bubble: as wide as the longest text line / header row (up to
            // BUBBLE_MAX_W); outgoing hugs the right edge, incoming the left one.
            gfx.setTextSize(2);
            int contentW = 0;
            for (const auto& line : lines) {
                contentW = std::max(contentW, gfx.textWidth(line.c_str()));
            }
            gfx.setTextSize(1);
            int headW = gfx.textWidth(headLeft) + 12 + gfx.textWidth(timeStr);
            if (msg.isOutgoing) headW += 20; // room for the single/double check or the error icon
            int boxW = std::min(BUBBLE_MAX_W, std::max(contentW, headW) + 2 * BUBBLE_PAD_X);
            int boxX = msg.isOutgoing ? (480 - CHAT_SIDE_MARGIN - boxW) : CHAT_SIDE_MARGIN;
            int boxY = curY;

            // Bubble: outgoing light gray, incoming white, each with a 1 px black border.
            const uint16_t fill = msg.isOutgoing ? TFT_LIGHTGRAY : TFT_WHITE;
            gfx.drawRoundRect(boxX, boxY, boxW, boxH, 6, TFT_BLACK);
            gfx.fillRoundRect(boxX + 1, boxY + 1, boxW - 2, boxH - 2, 5, fill);

            const int textX = boxX + BUBBLE_PAD_X;
            const int headRight = boxX + boxW - BUBBLE_PAD_X;

            // Header row: sender info on the left, timestamp (+ delivery state for outgoing) right.
            gfx.setTextColor(TFT_BLACK, fill);
            gfx.setTextDatum(textdatum_t::top_left);
            gfx.setTextSize(1);
            gfx.drawString(headLeft, textX, boxY + BUBBLE_HEAD_Y);

            gfx.setTextDatum(textdatum_t::top_right);
            if (msg.isOutgoing && msg.isFailed) {
                gfx.drawString(timeStr, headRight - 16, boxY + BUBBLE_HEAD_Y);
                drawErrorIcon(gfx, headRight - 11, boxY + BUBBLE_HEAD_Y, TFT_BLACK);
            } else if (msg.isOutgoing && msg.isSending) {
                gfx.drawString(timeStr, headRight - 16, boxY + BUBBLE_HEAD_Y);
                gfx.drawString("...", headRight, boxY + BUBBLE_HEAD_Y);
            } else if (msg.isOutgoing) {
                // Checkmark (single = sent, double = ACK) flush with the bubble's right padding.
                if (msg.isAcked) {
                    gfx.drawString(timeStr, headRight - 17, boxY + BUBBLE_HEAD_Y);
                    drawCheckmark(gfx, headRight - 13, boxY + BUBBLE_HEAD_Y, true, TFT_BLACK);
                } else {
                    gfx.drawString(timeStr, headRight - 12, boxY + BUBBLE_HEAD_Y);
                    drawCheckmark(gfx, headRight - 8, boxY + BUBBLE_HEAD_Y, false, TFT_BLACK);
                }
            } else {
                gfx.drawString(timeStr, headRight, boxY + BUBBLE_HEAD_Y);
            }

            // Wrapped message text
            gfx.setTextColor(TFT_BLACK, fill);
            gfx.setTextDatum(textdatum_t::top_left);
            gfx.setTextSize(2);
            for (size_t l = 0; l < lines.size(); ++l) {
                gfx.drawString(lines[l].c_str(), textX, boxY + BUBBLE_TEXT_Y + (int)l * BUBBLE_LINE_H);
            }

            curY += boxH + BUBBLE_GAP;
        }
    }

    const int composeY = composeTop();
    gfx.drawFastHLine(0, composeY, 480, TFT_BLACK);
    gfx.drawRoundRect(CHAT_SIDE_MARGIN, composeY + 8, COMPOSE_BOX_W, 48, 6, TFT_BLACK);
    gfx.fillRoundRect(CHAT_SIDE_MARGIN + 2, composeY + 10, COMPOSE_BOX_W - 4, 44, 4, TFT_LIGHTGRAY);
    gfx.setTextColor(TFT_BLACK, TFT_LIGHTGRAY);
    gfx.setTextDatum(textdatum_t::middle_left);
    gfx.setTextSize(2);
    gfx.drawString(" > Write message...", CHAT_SIDE_MARGIN + 15, composeY + 32);
}

void ViewChat::draw(M5GFX& gfx) {
    if (s_mode == ChatMode::ConversationList) {
        drawConversationList(gfx);
    } else {
        drawChatMessages(gfx);
    }
}

bool ViewChat::handleListTouch(const TouchEvent& ev) {
    // 1. Swipe Up -> Next page
    if (ev.type == TouchEventType::SwipeUp) {
        auto items = getConversationList();
        const size_t pageSize = conversationPageSize();
        int totalPages = items.empty() ? 1 : (int)((items.size() + pageSize - 1) / pageSize);
        if (s_listPage < totalPages) {
            s_listPage++;
            UIEngine::getInstance().requestFullRefresh();
        }
        return true;
    }

    // 2. Swipe Down -> Previous page
    if (ev.type == TouchEventType::SwipeDown) {
        if (s_listPage > 1) {
            s_listPage--;
            UIEngine::getInstance().requestFullRefresh();
        }
        return true;
    }

    if (ev.type != TouchEventType::Click && ev.type != TouchEventType::Up) return false;

    auto items = getConversationList();
    const size_t pageSize = conversationPageSize();
    int totalPages = items.empty() ? 1 : (int)((items.size() + pageSize - 1) / pageSize);
    if (s_listPage < 1) s_listPage = 1;
    if (s_listPage > totalPages) s_listPage = totalPages;

    size_t startIdx = (size_t)(s_listPage - 1) * pageSize;
    size_t endIdx = std::min(startIdx + pageSize, items.size());

    int y = viewBodyTop();
    for (size_t i = startIdx; i < endIdx; ++i) {
        if (ev.y >= y && ev.y <= y + CONV_CARD_H) {
            if (items[i].isChannel) {
                s_mode = ChatMode::ChannelChat;
                s_activeChannelPreset = items[i].channelPreset;
                s_currentPage = 0;
                s_lastMessageCount = MeshService::getInstance().getBroadcastMessageCountForPreset(s_activeChannelPreset.c_str());
                MeshService::getInstance().markChannelMessagesRead(s_activeChannelPreset.c_str());
            } else {
                s_mode = ChatMode::DirectMessage;
                s_activeTargetNode = items[i].nodeNum;
                s_currentPage = 0;
                s_lastMessageCount = MeshService::getInstance().getDirectMessageCount(s_activeTargetNode);
                MeshService::getInstance().markDirectMessagesRead(s_activeTargetNode);
            }
            UIEngine::getInstance().requestStatusBarRedraw();
            UIEngine::getInstance().requestFullRefresh();
            return true;
        }
        y += CONV_CARD_STEP;
    }
    return false;
}

// Sending can still fail (radio busy, frame too large, peer key not known yet). Never swallow the text
// silently: hand it back to the keyboard so the user can retry instead of losing the message, and log
// the reason. sendX() returning false used to be ignored, so the message simply vanished.
static void sendChannelText(const std::string& preset, const std::string& text) {
    if (text.empty()) return;
    if (MeshService::getInstance().sendBroadcastMessage(text.c_str(), preset.c_str())) return;
    ESP_LOGW("ViewChat", "Channel '%s' send failed: text returned to the keyboard", preset.c_str());
    BSP::getInstance().click();
    UIEngine::getInstance().openKeyboard(text, [preset](const std::string& retry) {
        sendChannelText(preset, retry);
    });
}

static void sendDirectText(uint32_t nodeNum, const std::string& text) {
    if (text.empty()) return;
    if (MeshService::getInstance().sendDirectMessage(nodeNum, text.c_str())) return;
    ESP_LOGW("ViewChat", "DM send to !%08x failed: text returned to the keyboard", (unsigned)nodeNum);
    BSP::getInstance().click();
    UIEngine::getInstance().openKeyboard(text, [nodeNum](const std::string& retry) {
        sendDirectText(nodeNum, retry);
    });
}

// Pagination from the physical buttons (BtnA click = up, BtnB click = down). Same semantics as the
// swipes: in the conversation list -1 goes back to the previous page and +1 to the next one; inside a
// chat -1 shows older messages and +1 newer ones (page 1 is the oldest, page N the newest).
bool ViewChat::scrollPage(int8_t direction) {
    if (direction == 0) return false;

    if (s_mode == ChatMode::ConversationList) {
        auto items = getConversationList();
        const size_t pageSize = conversationPageSize();
        int totalPages = items.empty() ? 1 : (int)((items.size() + pageSize - 1) / pageSize);
        if (s_listPage < 1) s_listPage = 1;
        if (s_listPage > totalPages) s_listPage = totalPages;
        const int next = s_listPage + ((direction > 0) ? 1 : -1);
        if (next < 1 || next > totalPages) return true; // at the edge: consume the click, no redraw
        s_listPage = next;
        UIEngine::getInstance().requestFullRefresh();
        return true;
    }

    std::vector<ChatMessage> msgs;
    if (s_mode == ChatMode::ChannelChat) {
        msgs = MeshService::getInstance().getBroadcastMessagesForPreset(s_activeChannelPreset.c_str());
    } else {
        msgs = MeshService::getInstance().getDirectMessages(s_activeTargetNode);
    }
    const int totalPages = (int)computeChatPageStarts(msgs).size();
    if (s_currentPage < 1) s_currentPage = totalPages;
    if (s_currentPage > totalPages) s_currentPage = totalPages;
    const int next = s_currentPage + ((direction > 0) ? 1 : -1);
    if (next < 1 || next > totalPages) return true;
    s_currentPage = next;
    UIEngine::getInstance().requestFullRefresh();
    return true;
}

bool ViewChat::handleChatTouch(const TouchEvent& ev) {
    // Return to the conversation list only for an inward swipe from an edge.
    if (isEdgeBackSwipe(ev)) {
        returnToList();
        return true;
    }

    // 2. Pagination swipe:
    // SwipeDown -> older page (P - 1)
    if (ev.type == TouchEventType::SwipeDown) {
        if (s_currentPage > 1) {
            s_currentPage--;
            UIEngine::getInstance().requestFullRefresh();
        }
        return true;
    }
    // SwipeUp -> newer page (P + 1)
    if (ev.type == TouchEventType::SwipeUp) {
        std::vector<ChatMessage> msgs;
        if (s_mode == ChatMode::ChannelChat) {
            msgs = MeshService::getInstance().getBroadcastMessagesForPreset(s_activeChannelPreset.c_str());
        } else {
            msgs = MeshService::getInstance().getDirectMessages(s_activeTargetNode);
        }
        int totalPages = (int)computeChatPageStarts(msgs).size();
        if (s_currentPage < totalPages) {
            s_currentPage++;
            UIEngine::getInstance().requestFullRefresh();
        }
        return true;
    }

    if (ev.type != TouchEventType::Click && ev.type != TouchEventType::Up) return false;

    // 3. Tap Header to go back to conversation list
    const int top = viewTop();
    if (ev.y >= top && ev.y <= top + VIEW_HEADER_HEIGHT) {
        returnToList();
        return true;
    }

    // 4. Tap Compose Bar (with vertical padding around the box)
    if (ev.x >= CHAT_SIDE_MARGIN && ev.x < CHAT_SIDE_MARGIN + COMPOSE_BOX_W &&
        ev.y >= composeTop() - 4 && ev.y < viewBottom() - 1) {
        if (s_mode == ChatMode::ChannelChat) {
            const std::string preset = s_activeChannelPreset;
            UIEngine::getInstance().openKeyboard("", [preset](const std::string& text) {
                sendChannelText(preset, text);
                s_currentPage = 0;
                UIEngine::getInstance().requestFullRefresh();
            });
            return true;
        } else if (s_mode == ChatMode::DirectMessage) {
            uint32_t target = s_activeTargetNode;
            UIEngine::getInstance().openKeyboard("", [target](const std::string& text) {
                sendDirectText(target, text);
                s_currentPage = 0;
                UIEngine::getInstance().requestFullRefresh();
            });
            return true;
        }
    }

    return false;
}

bool ViewChat::handleTouch(const TouchEvent& ev) {
    if (s_mode == ChatMode::ConversationList) {
        return handleListTouch(ev);
    } else {
        return handleChatTouch(ev);
    }
}

} // namespace MonoMesh
