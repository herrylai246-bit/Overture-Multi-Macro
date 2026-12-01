# Overture哥のMulti Macro

Overture哥のMulti Macro 是 Sol's RNG 的 Windows 工具，支援單帳及多開。Macro 會從 Roblox Player 的遊戲紀錄辨識天氣變化，並將偵測時間和帳戶名稱傳送到 Discord。

**[下載最新 Windows 版](https://github.com/herrylai246-bit/Overture-Multi-Macro/releases/latest/download/Overture-Multi-Macro.zip)** · [版本紀錄](https://github.com/herrylai246-bit/Overture-Multi-Macro/releases)

## 安裝與更新

1. 在已安裝 Roblox Player 的 Windows 10 或 11（64 位元）電腦下載 `Overture-Multi-Macro.zip`。
2. 將整個 ZIP 解壓縮至空資料夾，開啟 `Install.bat`。安裝程式會檢查帳戶登入需要的 Microsoft Edge WebView2 Runtime。
3. 從桌面或開始功能表的捷徑啟動 Macro。

使用 Beta 5 或 v1.0.x 的使用者，可在「儀表板」按 **檢查更新**。Beta 4 或更早版本請先關閉 Macro，再依照上面的步驟手動安裝。設定儲存在 `%APPDATA%\OvertureMultiMacro`。

## 第一次使用

1. 開啟「通知」，填入 Discord Webhook 並發送測試訊息，確認通知送達預期的頻道。
2. 用 Roblox Player 進入 Sol's RNG。如要讓 Macro 啟動或重新加入私人伺服器，請切到多開模式，在「帳戶」登入並儲存該帳戶的私服連結。
3. 回到「儀表板」，按 **開始偵測**。預設快捷鍵為 **F1** 開始、**F2** 停止全部，可在「快捷鍵」更改。

## 功能

| 功能 | 使用方式 |
| --- | --- |
| 天氣通知 | 各帳戶分開追蹤。Glitched、Dreamspace 和 Cyberspace 屬於稀有天氣，可在 Discord 通知中標註 `@everyone`。 |
| 多帳戶 | 各帳戶可設定獨立私服連結和 Webhook。首次啟用多開時，先關閉 Roblox，再到「帳戶」按「啟用 Roblox 多開」。 |
| 私服驗證與重連 | 可選擇在確認進入錯誤伺服器後暫停該帳戶，或重新加入其私服。選擇暫停時，回到本人私服並通過驗證後會恢復。 |
| 自動道具與防掛機 | 可按道具設定數量與使用間隔，並在「防掛機」設定動作和執行間隔。 |
| Sinister S. / P. | 可分別開關通知。Macro 依 Graveyard 或 Pumpkin Moon 持續滿三分鐘、遊戲紀錄仍在更新等條件推斷 NPC 出現。 |
| Eden | 在「Eden」頁獨立啟動影像偵測。可先使用合成測試，確認背景擷取助手能讀取遊戲畫面。 |

## 排解問題

如果 Discord 收不到訊息，先用「通知」頁測試 Webhook，再查看儀表板有沒有辨識到當前 Roblox 帳戶及私服驗證狀態。回報時請附上 Macro 版本、單帳或多開模式，以及問題發生時間。需要分享紀錄時，請使用儀表板的 **匯出安全診斷**；含 Cookie 的完整設定匯出檔應只用於本人移機。

## 鳴謝

本專案的開發靈感來自 **multiscope** 與 **j.jaram**。
