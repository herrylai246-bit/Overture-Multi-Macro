#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include <zlib.h>

#include "checks/auto_items_policy_checks.hpp"
#include "checks/disconnect_rejoin_checks.hpp"
#include "checks/input_turn_checks.hpp"
#include "checks/play_click_checks.hpp"
#include "checks/inventory_locator_checks.hpp"
#include "checks/template_match_checks.hpp"
#include "checks/daily_claim_checks.hpp"

namespace {

bool decodePng(const std::vector<std::uint8_t>& file, int& width, int& height,
               std::vector<std::uint8_t>& bgra) {
    if (file.size() < 8 || file[0] != 0x89 || file[1] != 'P' || file[2] != 'N' ||
        file[3] != 'G') {
        return false;
    }
    std::vector<std::uint8_t> compressed;
    width = 0;
    height = 0;
    size_t pos = 8;
    while (pos + 8 <= file.size()) {
        const std::uint32_t length = (std::uint32_t{file[pos]} << 24) |
                                    (std::uint32_t{file[pos + 1]} << 16) |
                                    (std::uint32_t{file[pos + 2]} << 8) |
                                    file[pos + 3];
        if (pos + 12 + length > file.size()) return false;
        const char* type = reinterpret_cast<const char*>(file.data() + pos + 4);
        const std::uint8_t* chunk = file.data() + pos + 8;
        if (type[0] == 'I' && type[1] == 'H' && type[2] == 'D' && type[3] == 'R') {
            width = static_cast<int>((std::uint32_t{chunk[0]} << 24) |
                                     (std::uint32_t{chunk[1]} << 16) |
                                     (std::uint32_t{chunk[2]} << 8) | chunk[3]);
            height = static_cast<int>((std::uint32_t{chunk[4]} << 24) |
                                      (std::uint32_t{chunk[5]} << 16) |
                                      (std::uint32_t{chunk[6]} << 8) | chunk[7]);
            if (chunk[8] != 8 || chunk[9] != 6 || chunk[12] != 0) return false;
        } else if (type[0] == 'I' && type[1] == 'D' && type[2] == 'A' &&
                   type[3] == 'T') {
            compressed.insert(compressed.end(), chunk, chunk + length);
        } else if (type[0] == 'I' && type[1] == 'E' && type[2] == 'N' &&
                   type[3] == 'D') {
            break;
        }
        pos += static_cast<size_t>(12) + length;
    }
    if (width < 4 || height < 4 || width > 4096 || height > 4096 ||
        compressed.empty()) {
        return false;
    }
    const size_t stride = static_cast<size_t>(width) * 4;
    uLongf rawSize =
        static_cast<uLongf>(static_cast<size_t>(height) * (stride + 1));
    std::vector<std::uint8_t> raw(rawSize);
    if (uncompress(raw.data(), &rawSize, compressed.data(), compressed.size()) !=
            Z_OK ||
        rawSize < static_cast<uLongf>(static_cast<size_t>(height) * (stride + 1))) {
        return false;
    }
    bgra.assign(static_cast<size_t>(height) * stride, 0);
    std::vector<std::uint8_t> previous(stride, 0);
    size_t cursor = 0;
    auto paeth = [](int a, int b, int c) {
        const int p = a + b - c;
        const int pa = std::abs(p - a);
        const int pb = std::abs(p - b);
        const int pc = std::abs(p - c);
        if (pa <= pb && pa <= pc) return a;
        if (pb <= pc) return b;
        return c;
    };
    for (int y = 0; y < height; ++y) {
        const int filter = raw[cursor++];
        std::vector<std::uint8_t> row(raw.begin() + static_cast<std::ptrdiff_t>(cursor),
                                      raw.begin() + static_cast<std::ptrdiff_t>(cursor + stride));
        cursor += stride;
        for (size_t x = 0; x < stride; ++x) {
            const int left = x >= 4 ? row[x - 4] : 0;
            const int up = previous[x];
            const int upLeft = x >= 4 ? previous[x - 4] : 0;
            int value = row[x];
            if (filter == 1) value += left;
            else if (filter == 2) value += up;
            else if (filter == 3) value += (left + up) / 2;
            else if (filter == 4) value += paeth(left, up, upLeft);
            else if (filter != 0) return false;
            row[x] = static_cast<std::uint8_t>(value & 255);
        }
        for (int x = 0; x < width; ++x) {
            const size_t source = static_cast<size_t>(x) * 4;
            const size_t target =
                (static_cast<size_t>(y) * width + x) * 4;
            bgra[target] = row[source + 2];
            bgra[target + 1] = row[source + 1];
            bgra[target + 2] = row[source];
            bgra[target + 3] = row[source + 3];
        }
        previous.swap(row);
    }
    return true;
}

bool loadPng(const char* path, int& width, int& height,
             std::vector<std::uint8_t>& bgra) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return false;
    std::vector<std::uint8_t> file((std::istreambuf_iterator<char>(input)),
                                   std::istreambuf_iterator<char>());
    return decodePng(file, width, height, bgra);
}

bool loadTemplate(const char* fileName, int& width, int& height,
                  std::vector<std::uint8_t>& bgra) {
    const std::string path =
        std::string("assets/inventory-templates/") + fileName;
    std::ifstream input(path, std::ios::binary);
    if (!input) return false;
    std::vector<std::uint8_t> file((std::istreambuf_iterator<char>(input)),
                                   std::istreambuf_iterator<char>());
    return decodePng(file, width, height, bgra);
}

void paintBgra(std::vector<std::uint8_t>& image, int imageW,
               const std::vector<std::uint8_t>& sprite, int spriteW,
               int spriteH, int originX, int originY) {
    for (int y = 0; y < spriteH; ++y) {
        const size_t source = static_cast<size_t>(y) * spriteW * 4;
        const size_t target =
            (static_cast<size_t>(originY + y) * imageW + originX) * 4;
        std::copy_n(sprite.data() + source, static_cast<size_t>(spriteW) * 4,
                    image.data() + target);
    }
}

void fillBgra(std::vector<std::uint8_t>& image, std::uint8_t blue,
              std::uint8_t green, std::uint8_t red) {
    for (size_t pixel = 0; pixel < image.size(); pixel += 4) {
        image[pixel] = blue;
        image[pixel + 1] = green;
        image[pixel + 2] = red;
        image[pixel + 3] = 255;
    }
}

void paintOpaque(std::vector<std::uint8_t>& image, int imageW,
                 const std::vector<std::uint8_t>& sprite, int spriteW,
                 int spriteH, int originX, int originY, int maxSpriteY) {
    const int rows = maxSpriteY < spriteH ? maxSpriteY : spriteH;
    for (int y = 0; y < rows; ++y) {
        for (int x = 0; x < spriteW; ++x) {
            const size_t source =
                (static_cast<size_t>(y) * spriteW + x) * 4;
            if (sprite[source + 3] < 128) continue;
            const size_t target =
                (static_cast<size_t>(originY + y) * imageW + originX + x) * 4;
            std::copy_n(sprite.data() + source, 4, image.data() + target);
        }
    }
}

bool near(double actual, double expected) {
    return std::fabs(actual - expected) <= 2.0;
}

}  // namespace

// Linux-side driver for the same checks the Windows suite runs.
int main() {
    int failures = 0;
    auto report = [&](bool ok, const char* what) {
        if (ok) {
            std::printf("ok %s\n", what);
            return;
        }
        ++failures;
        std::fprintf(stderr, "FAIL %s\n", what);
    };
    autoItemsPolicyChecks(report);
    inputTurnChecks(report);
    disconnectRejoinChecks(report);
    playClickChecks(report);
    inventoryLocatorChecks(report);
    templateMatchChecks(report);
    int claimW = 0;
    int claimH = 0;
    int fg0W = 0;
    int fg0H = 0;
    int fg3W = 0;
    int fg3H = 0;
    int henryW = 0;
    int henryH = 0;
    std::vector<std::uint8_t> claimPixels;
    std::vector<std::uint8_t> fg0Pixels;
    std::vector<std::uint8_t> fg3Pixels;
    std::vector<std::uint8_t> henryPixels;
    std::vector<std::uint8_t> dailyClosePixels;
    std::vector<std::uint8_t> claimedPixels;
    std::vector<std::uint8_t> closeRefPixels;
    int dailyCloseW = 0;
    int dailyCloseH = 0;
    int claimedW = 0;
    int claimedH = 0;
    int closeRefW = 0;
    int closeRefH = 0;
    const bool claimLoaded =
        loadPng("assets/daily-rewards/claim.png", claimW, claimH, claimPixels);
    const bool dailyCloseLoaded = loadPng(
        "assets/daily-rewards/close.png", dailyCloseW, dailyCloseH,
        dailyClosePixels);
    const bool claimedLoaded = loadPng(
        "assets/daily-rewards/claimed.png", claimedW, claimedH, claimedPixels);
    const bool closeRefLoaded = loadPng(
        "test-assets/daily-claim/daily-rewards-close-ref.png", closeRefW,
        closeRefH, closeRefPixels);
    const bool fg0Loaded = loadPng("test-assets/daily-claim/fg0_800x1360.png",
                                   fg0W, fg0H, fg0Pixels);
    const bool fg3Loaded = loadPng("test-assets/daily-claim/fg3_800x599.png",
                                   fg3W, fg3H, fg3Pixels);
    const bool henryLoaded =
        loadPng("test-assets/daily-claim/henry-daily-rewards-ref.png", henryW,
                henryH, henryPixels);
    report(claimLoaded && fg0Loaded && fg3Loaded && henryLoaded &&
               dailyCloseLoaded && claimedLoaded && closeRefLoaded,
           "daily claim fixtures decode");
    dailyClaimChecks(
        report, claimLoaded ? claimPixels.data() : nullptr, claimW, claimH,
        fg0Loaded ? fg0Pixels.data() : nullptr, fg0W, fg0H,
        fg3Loaded ? fg3Pixels.data() : nullptr, fg3W, fg3H,
        henryLoaded ? henryPixels.data() : nullptr, henryW, henryH,
        dailyCloseLoaded ? dailyClosePixels.data() : nullptr, dailyCloseW,
        dailyCloseH, closeRefLoaded ? closeRefPixels.data() : nullptr,
        closeRefW, closeRefH, claimedLoaded ? claimedPixels.data() : nullptr,
        claimedW, claimedH);

    int claimedButtonW = 0;
    int claimedButtonH = 0;
    std::vector<std::uint8_t> claimedButton;
    const bool claimedButtonLoaded = loadPng(
        "test-assets/daily-claim/claimed-button-200x31.png",
        claimedButtonW, claimedButtonH, claimedButton);
    report(claimedButtonLoaded && claimedButtonW == 200 && claimedButtonH == 31,
           "reported wider Claimed! button fixture decodes");
    if (claimedButtonLoaded && claimedLoaded) {
        const auto claimedTemplate = inventory_match::grayFromBgra(
            claimedPixels.data(), claimedW, claimedH, claimedW * 4);
        const daily_claim::detail::ClaimOutline outline{
            true, 0, 0, claimedButtonW, claimedButtonH,
            claimedButtonW / 2, claimedButtonH / 2};
        report(daily_claim::hasClaimedLabel(claimedButton.data(), claimedButtonW * 4,
                                           outline, claimedTemplate),
               "wider Claimed! rendering is confirmed by the aligned suffix");
    }

    const auto_items::InventoryControl controls[] = {
        auto_items::InventoryControl::Open,
        auto_items::InventoryControl::ItemsTab,
        auto_items::InventoryControl::Search,
        auto_items::InventoryControl::FirstSlot,
        auto_items::InventoryControl::Use,
        auto_items::InventoryControl::Close,
    };
    bool shipped = true;
    for (auto_items::InventoryControl control : controls) {
        const inventory_match::ControlPolicy policy =
            inventory_match::policyFor(control);
        int width = 0;
        int height = 0;
        std::vector<std::uint8_t> pixels;
        if (!loadTemplate(policy.fileName, width, height, pixels) ||
            (policy.anchorW > 0 &&
             (policy.anchorX + policy.anchorW > width ||
              policy.anchorY + policy.anchorH > height))) {
            shipped = false;
        }
    }
    report(shipped, "the six shipped templates decode and contain their anchors");

    int openW = 0;
    int openH = 0;
    std::vector<std::uint8_t> openPixels;
    const bool openLoaded = loadTemplate("open.png", openW, openH, openPixels);
    constexpr int kOpenX = 40;
    constexpr int kOpenY = 50;
    std::vector<std::uint8_t> canvas(400 * 300 * 4, 28);
    if (openLoaded) {
        paintBgra(canvas, 400, openPixels, openW, openH, kOpenX, kOpenY);
    }
    inventory_match::MatchOptions oneScale;
    oneScale.scales = {1};
    const inventory_match::MatchResult openMatch =
        openLoaded ? inventory_match::matchControl(
                         inventory_match::grayFromBgra(canvas.data(), 400, 300,
                                                       400 * 4),
                         inventory_match::grayFromBgra(openPixels.data(), openW,
                                                       openH, openW * 4),
                         auto_items::InventoryControl::Open, oneScale)
                   : inventory_match::MatchResult{};
    report(openLoaded && openMatch.found && openMatch.score > 0.95 &&
               near(openMatch.centerX, kOpenX + openW / 2.0) &&
               near(openMatch.centerY, kOpenY + openH / 2.0),
           "the open-bag template is found at its center");

    constexpr int kHdW = 1920;
    constexpr int kHdH = 1080;
    constexpr int kHdX = 137;
    constexpr int kHdY = 241;
    std::vector<std::uint8_t> hd(static_cast<size_t>(kHdW) * kHdH * 4, 30);
    if (openLoaded) {
        for (size_t pixel = 0; pixel < hd.size(); pixel += 4) {
            hd[pixel] = static_cast<std::uint8_t>(20 + (pixel * 3) % 40);
            hd[pixel + 1] = static_cast<std::uint8_t>(15 + (pixel * 5) % 30);
            hd[pixel + 2] = static_cast<std::uint8_t>(10 + (pixel * 7) % 25);
        }
        paintBgra(hd, kHdW, openPixels, openW, openH, kHdX, kHdY);
    }
    const inventory_match::MatchResult hdOpen =
        openLoaded ? inventory_match::matchControl(
                         inventory_match::grayFromBgra(hd.data(), kHdW, kHdH,
                                                       kHdW * 4),
                         inventory_match::grayFromBgra(openPixels.data(), openW,
                                                       openH, openW * 4),
                         auto_items::InventoryControl::Open)
                   : inventory_match::MatchResult{};
    report(openLoaded && hdOpen.found && hdOpen.score > 0.95 &&
               near(hdOpen.leftX, kHdX) && near(hdOpen.leftY, kHdY),
           "the open-bag icon is found on a 1080p frame");

    int useW = 0;
    int useH = 0;
    std::vector<std::uint8_t> usePixels;
    const bool useLoaded = loadTemplate("use.png", useW, useH, usePixels);
    const inventory_match::MatchResult wrong =
        (openLoaded && useLoaded)
            ? inventory_match::matchControl(
                  inventory_match::grayFromBgra(canvas.data(), 400, 300, 400 * 4),
                  inventory_match::grayFromBgra(usePixels.data(), useW, useH,
                                                useW * 4),
                  auto_items::InventoryControl::Use, oneScale)
            : inventory_match::MatchResult{};
    report(openLoaded && useLoaded && !wrong.found,
           "the Use template does not click the bag icon");

    int slotW = 0;
    int slotH = 0;
    std::vector<std::uint8_t> slotPixels;
    const bool slotLoaded =
        loadTemplate("firstSlot.png", slotW, slotH, slotPixels);
    std::vector<std::uint8_t> slots(320 * 280 * 4, 18);
    constexpr int kSlotX = 24;
    constexpr int kUpperY = 20;
    constexpr int kLowerY = 150;
    if (slotLoaded) {
        paintBgra(slots, 320, slotPixels, slotW, slotH, kSlotX, kUpperY);
        paintBgra(slots, 320, slotPixels, slotW, slotH, kSlotX, kLowerY);
        for (int y = 30; y < slotH - 8; ++y) {
            for (int x = 18; x < slotW - 8; ++x) {
                const size_t upper =
                    (static_cast<size_t>(kUpperY + y) * 320 + kSlotX + x) * 4;
                const size_t lower =
                    (static_cast<size_t>(kLowerY + y) * 320 + kSlotX + x) * 4;
                slots[upper] = 90;
                slots[upper + 1] = 40;
                slots[upper + 2] = 20;
                slots[lower] = 20;
                slots[lower + 1] = 70;
                slots[lower + 2] = 140;
            }
        }
    }
    const inventory_match::MatchResult slotMatch =
        slotLoaded ? inventory_match::matchControl(
                         inventory_match::grayFromBgra(slots.data(), 320, 280,
                                                       320 * 4),
                         inventory_match::grayFromBgra(slotPixels.data(), slotW,
                                                       slotH, slotW * 4),
                         auto_items::InventoryControl::FirstSlot, oneScale)
                   : inventory_match::MatchResult{};
    report(slotLoaded && slotMatch.found &&
               near(slotMatch.centerX, kSlotX + slotW / 2.0) &&
               near(slotMatch.centerY, kUpperY + slotH / 2.0),
           "the first slot clicks the upper cell center, not the item art");

    int searchW = 0;
    int searchH = 0;
    std::vector<std::uint8_t> searchPixels;
    const bool searchLoaded =
        loadTemplate("search.png", searchW, searchH, searchPixels);
    std::vector<std::uint8_t> field(360 * 160 * 4, 22);
    constexpr int kSearchX = 30;
    constexpr int kSearchY = 40;
    if (searchLoaded) {
        paintBgra(field, 360, searchPixels, searchW, searchH, kSearchX, kSearchY);
        const inventory_match::ControlPolicy searchPolicy =
            inventory_match::policyFor(auto_items::InventoryControl::Search);
        for (int y = 4; y < searchH - 4; ++y) {
            for (int x = searchPolicy.anchorW; x < searchW - 4; ++x) {
                const size_t pixel =
                    (static_cast<size_t>(kSearchY + y) * 360 + kSearchX + x) * 4;
                field[pixel] = 70;
                field[pixel + 1] = 70;
                field[pixel + 2] = 70;
            }
        }
    }
    const inventory_match::MatchResult searchMatch =
        searchLoaded ? inventory_match::matchControl(
                           inventory_match::grayFromBgra(field.data(), 360, 160,
                                                         360 * 4),
                           inventory_match::grayFromBgra(searchPixels.data(),
                                                         searchW, searchH,
                                                         searchW * 4),
                           auto_items::InventoryControl::Search, oneScale)
                     : inventory_match::MatchResult{};
    report(searchLoaded && searchMatch.found &&
               near(searchMatch.centerX, kSearchX + searchW / 2.0) &&
               near(searchMatch.centerY, kSearchY + searchH / 2.0),
           "a filled search box still clicks the middle of the field");

    auto onFill = [&](const char* label, auto_items::InventoryControl control,
                      const std::vector<std::uint8_t>& sprite, int spriteW,
                      int spriteH, std::uint8_t blue, std::uint8_t green,
                      std::uint8_t red) {
        if (spriteW < 4 || spriteH < 4) {
            report(false, label);
            return;
        }
        const int canvasW = spriteW + 48;
        const int canvasH = spriteH + 36;
        std::vector<std::uint8_t> colored(
            static_cast<size_t>(canvasW) * canvasH * 4);
        fillBgra(colored, blue, green, red);
        constexpr int kOriginX = 16;
        constexpr int kOriginY = 12;
        paintOpaque(colored, canvasW, sprite, spriteW, spriteH, kOriginX,
                    kOriginY, spriteH);
        inventory_match::MatchOptions exact;
        exact.scales = {1};
        exact.forceFactor = 1;
        const inventory_match::MatchResult hit = inventory_match::matchControl(
            inventory_match::grayFromBgra(colored.data(), canvasW, canvasH,
                                          canvasW * 4),
            inventory_match::grayFromBgra(sprite.data(), spriteW, spriteH,
                                          spriteW * 4),
            control, exact);
        report(hit.found && hit.score > 0.95 &&
                   near(hit.centerX, kOriginX + spriteW / 2.0) &&
                   near(hit.centerY, kOriginY + spriteH / 2.0),
               label);
    };
    if (openLoaded) {
        onFill("the backpack icon matches on green fill",
               auto_items::InventoryControl::Open, openPixels, openW, openH, 40,
               170, 50);
        onFill("the backpack icon matches on a night fill",
               auto_items::InventoryControl::Open, openPixels, openW, openH, 28,
               16, 12);
        const inventory_match::GrayImage openGray =
            inventory_match::grayFromBgra(openPixels.data(), openW, openH,
                                          openW * 4);
        int openKept = 0;
        for (std::uint8_t bit : openGray.mask) openKept += bit != 0 ? 1 : 0;
        report(openKept > 100 && openKept < openW * openH,
               "the backpack template keeps the white icon and ignores fill");
    } else {
        report(false, "the backpack icon matches on green fill");
    }
    int itemsW = 0;
    int itemsH = 0;
    std::vector<std::uint8_t> itemsPixels;
    if (loadTemplate("itemsTab.png", itemsW, itemsH, itemsPixels)) {
        onFill("the Items tab matches on a tinted fill",
               auto_items::InventoryControl::ItemsTab, itemsPixels, itemsW,
               itemsH, 30, 90, 40);
    } else {
        report(false, "the Items tab matches on a tinted fill");
    }
    if (searchLoaded) {
        onFill("the search field matches on a tinted fill",
               auto_items::InventoryControl::Search, searchPixels, searchW,
               searchH, 90, 40, 50);
    }
    if (useLoaded) {
        onFill("the Use button matches on a tinted fill",
               auto_items::InventoryControl::Use, usePixels, useW, useH, 20, 20,
               20);
    }
    if (slotLoaded) {
        onFill("the slot brackets match on a tinted fill",
               auto_items::InventoryControl::FirstSlot, slotPixels, slotW,
               slotH, 16, 16, 16);
    }
    int closeW = 0;
    int closeH = 0;
    std::vector<std::uint8_t> closePixels;
    const bool closeLoaded =
        loadTemplate("close.png", closeW, closeH, closePixels);
    const inventory_match::GrayImage closeGray =
        closeLoaded ? inventory_match::grayFromBgra(closePixels.data(), closeW,
                                                    closeH, closeW * 4)
                    : inventory_match::GrayImage{};
    report(closeLoaded && closeGray.mask.empty(),
           "the close glyph stays an opaque template");

    if (openLoaded) {
        const int columnW = openW + 40;
        const int columnH = openH * 2 + 48;
        std::vector<std::uint8_t> column(
            static_cast<size_t>(columnW) * columnH * 4);
        fillBgra(column, 24, 80, 30);
        constexpr int kIconX = 12;
        constexpr int kFullY = 90;
        paintOpaque(column, columnW, openPixels, openW, openH, kIconX, 8,
                    openH / 2);
        paintOpaque(column, columnW, openPixels, openW, openH, kIconX, kFullY,
                    openH);
        inventory_match::MatchOptions exact;
        exact.scales = {1};
        exact.forceFactor = 1;
        const inventory_match::MatchResult chosen =
            inventory_match::matchControl(
                inventory_match::grayFromBgra(column.data(), columnW, columnH,
                                              columnW * 4),
                inventory_match::grayFromBgra(openPixels.data(), openW, openH,
                                              openW * 4),
                auto_items::InventoryControl::Open, exact);
        report(chosen.found && near(chosen.centerY, kFullY + openH / 2.0),
               "the book-only icon above the backpack does not win");

        constexpr int kWideW = 960;
        constexpr int kWideH = 180;
        std::vector<std::uint8_t> outside(
            static_cast<size_t>(kWideW) * kWideH * 4);
        fillBgra(outside, 20, 24, 40);
        paintOpaque(outside, kWideW, openPixels, openW, openH, 760, 40, openH);
        const inventory_match::MatchResult offStrip =
            inventory_match::matchControl(
                inventory_match::grayFromBgra(outside.data(), kWideW, kWideH,
                                              kWideW * 4),
                inventory_match::grayFromBgra(openPixels.data(), openW, openH,
                                              openW * 4),
                auto_items::InventoryControl::Open, exact);
        report(!offStrip.found,
               "a backpack icon outside the left sidebar is ignored");
    }
    if (failures == 0) {
        std::printf("ALL AUTO ITEMS POLICY CHECKS PASSED\n");
        return 0;
    }
    std::fprintf(stderr, "%d auto items policy check(s) failed\n", failures);
    return 1;
}
