# Overture哥のMulti Macro

**Sol's RNG 天氣偵測及多開工具** · Windows 10 / 11（64 位元）· 繁體中文 · [BSD-3-Clause-Attribution](LICENSE)

[下載 v1.1.0](https://macro.114514.hk/api/download/1798743490636-a6277a31b70c-Overture-Multi-Macro.zip) · [第一次使用](#第一次使用) · [自行編譯](#自行編譯) · [更新紀錄](CHANGELOG.md) · [English](#english)

幾個帳戶一起等 Glitched，Discord 一響，第一件事就是看哪個帳戶遇上了、要進哪個私服。Multi Macro 會分開讀取每個 Roblox 視窗的遊戲紀錄，將帳戶名稱、天氣和出現時間傳到 Discord。你可以讓所有帳戶共用一個頻道，亦可以逐個指定 Webhook。

**v1.1.0 是我最後一次更新 Windows 版。** 多謝大家幫手測試，尤其是遇到問題後，願意再試幾次、把紀錄傳給我的玩家。我把這版的原始碼放在這裏，想改給自己用，或者接手繼續寫，都歡迎。

— Overture哥

## 第一次使用

下載上面的 Windows 版，解壓縮後開啟 `Overture-Multi-Macro.exe`。只想保留一個檔案，可以把這個 EXE 單獨移到常用的資料夾。想建立桌面捷徑，就在解壓後的資料夾執行 `Install.bat`。

如果正在使用 v1.0.3，在「儀表板」按 **檢查更新** 即可，原有設定會保留。

1. 在「通知」貼上 Discord Webhook 網址，按 **傳送測試**，確認訊息出現在你想用的頻道。
2. 用 Roblox Player 進入 Sol's RNG。只開一個視窗就選「單帳」。
3. 回到「儀表板」按 **開始偵測**，看看運作紀錄有沒有顯示你的帳戶和伺服器。

預設按 **F1** 開始偵測，**F2** 停止全部作業。按鍵有衝突，可以在「儀表板」的「快捷鍵」更改。

### 多開及私服驗證

先關閉所有 Roblox 視窗，切到「多開」，在「帳戶」按 **啟用 Roblox 多開**。按 **使用瀏覽器登入** 加入帳戶，選取該帳戶，貼上本人的私人伺服器連結，再按 **儲存連結**。設定好後選取要開的帳戶，按 **啟動所選帳戶**。瀏覽器登入需要 Microsoft Edge WebView2 Runtime。

「帳戶 Webhook」留空時，通知會送到「通知」頁指定的頻道。想分開收訊息，就在相應帳戶填入另一個 Webhook，再按 **儲存 Webhook**。

如果測試訊息收到，天氣通知卻沒出現，先看「儀表板」的私服驗證狀態。啟用「防誤報」的私服驗證後，Macro 會等到確認該帳戶身處本人私服才發送天氣通知。假如其中一個帳戶進錯服，可以選擇只暫停該帳戶的通知、防掛機和自動道具，其他帳戶繼續運作。

### 其他設定

| 分頁 | 用途 |
| --- | --- |
| 通知 | 查看天氣統計、設定截圖和稀有天氣通知。只有 Glitched、Dreamspace 和 Cyberspace 屬於稀有天氣。 |
| 自動道具 | 為每款道具設定使用數量、間隔和適用天氣。開始偵測後才會執行。 |
| 防掛機 | 設定動作和間隔。空白鍵會依次讓各帳戶跳躍，F15 只送到前景的 Roblox 視窗。 |
| Eden | 獨立啟動畫面偵測。可以先按「測試合成 Eden」檢查擷取助手。 |

這版沒有商人偵測、自動釣魚或 RDP 背景操作。「商人」和「釣魚」分頁仍然可見，但沒有可啟用的功能。

## 自行編譯

想修改程式可以從這裏開始。公開版沒有附上未確認可再分發的圖示、遊戲按鈕範本、Sinister 縮圖和 Eden 參考圖。自行編譯後會使用預設圖示，需要這些圖片的畫面辨識功能亦會受限。要直接掛機，請用頁頂的 Windows 版。

在 Windows x64 準備 Git、PowerShell 7 和 MinGW-w64（WinLibs POSIX/UCRT），將 `g++.exe` 和 `windres.exe` 所在的資料夾加入 PATH。編譯擷取助手另需 Visual Studio 的「使用 C++ 的桌面開發」、CMake 及 Windows SDK。

```powershell
git clone https://github.com/herrylai246-bit/Overture-Multi-Macro.git
Set-Location Overture-Multi-Macro
.\build-helper.ps1
.\build.ps1 -CodeOnly -SingleFile -Tests
```

成品在 `build\single-file\Overture-Multi-Macro.exe`。只改主程式的話，可以略過 `.\build-helper.ps1`，這樣編譯的版本不會包含擷取助手。

- 只跑離線回歸測試，用 `.\test.ps1 -Suite CodeOnly`。
- 檢查單檔版首次啟動、快取重用和檔案修復，用 Python 3 執行 `python tests/single_file_smoke.py`。測試會建立獨立的臨時設定。

### 從哪裏看起

| 想改的地方 | 相關程式碼 |
| --- | --- |
| 視窗、快捷鍵、設定和更新 | [src/app](src/app) |
| 帳戶啟動、日誌配對和私服查詢 | [src/accounts](src/accounts) · [src/roblox](src/roblox) |
| 天氣判斷和 Discord 通知 | [src/detection](src/detection) · [src/discord](src/discord) |
| 自動道具、防掛機及畫面擷取 | [src/automation](src/automation) · [src/capture](src/capture) · [capture-helper](capture-helper) |

## 設定和診斷

帳戶和設定放在 `%APPDATA%\OvertureMultiMacro`。單檔版首次啟動時，會將字型、載入器和擷取助手等檔案放到 `%LOCALAPPDATA%\OvertureMultiMacro\Runtime`。

需要分享紀錄時，請用「儀表板」的 **匯出安全診斷**，先檢查內容再貼出。請勿公開完整設定檔、Cookie、私服連結或 Webhook。

## 授權與鳴謝

這份原始碼採用 [BSD with attribution](LICENSE)（[BSD-3-Clause-Attribution](https://spdx.org/licenses/BSD-3-Clause-Attribution.html)）。你可以自行修改、閉源發佈或收費。

**如果你將這份程式碼或修改版分享給其他人，無論發佈原始碼還是 EXE，都要保留以下鳴謝。**

> This product includes software developed by the creator of Overture Multi Macro, Overture哥.

建議把這句放在 README、About（關於）或 Credits（鳴謝），方便使用者看到。授權條款沒有指定位置。

發佈原始碼時，請保留版權聲明、授權條件及免責聲明。發佈 EXE 時，請在隨附文件或其他材料中一併提供。未經書面同意，請勿以作者或貢獻者的名義為你的產品背書。

先前按 MIT 取得的副本仍適用原有條款，包括已發佈的 Windows v1.1.0（Build 14）。字型和 WebView2 SDK 沿用各自的授權，詳見[第三方元件與素材說明](THIRD-PARTY-NOTICES.md)。

開發靈感來自 **MultiScope** 和 **j.jaram**。多謝 Glitched Hunting 的成員一起選出 Windows 版圖示。

## English

Overture Multi Macro tracks Sol's RNG biomes across multiple Roblox accounts on Windows. Each account can send alerts to its own Discord webhook. With private server verification enabled, alerts wait until the Macro confirms that the account owns the current server.

**v1.1.0 is the final Windows release.** [Download the Windows ZIP](https://macro.114514.hk/api/download/1798743490636-a6277a31b70c-Overture-Multi-Macro.zip), extract it and run `Overture-Multi-Macro.exe`. The interface is in Traditional Chinese. Press **F1** to start detection and **F2** to stop all tasks.

To build from source, follow the [PowerShell commands](#自行編譯) above. The public source omits artwork and game screenshots with unconfirmed redistribution rights. Features that match those images are limited in self-built copies. See [third-party notices](THIRD-PARTY-NOTICES.md) for details.

### Attribution

[BSD-3-Clause-Attribution](LICENSE) allows commercial and closed-source use. When redistributing the original or modified software in any form, keep this acknowledgment:

> This product includes software developed by the creator of Overture Multi Macro, Overture哥.

We recommend placing it in your README, About page or Credits. The license leaves the placement up to you. Retain the copyright notice, conditions and disclaimer in source distributions, and reproduce them in the documentation or other materials supplied with binaries. The license also restricts the use of names for endorsement. Earlier MIT grants remain in effect.
