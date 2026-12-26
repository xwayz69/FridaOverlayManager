// Paste this into Google Sheets -> Extensions -> Apps Script -> Deploy -> New deployment -> Web app (Execute as: Me, Who has access: Anyone)
function doPost(e) {
  var sheet = SpreadsheetApp.getActiveSpreadsheet().getSheetByName("Users");
  if (!sheet) {
    sheet = SpreadsheetApp.getActiveSpreadsheet().insertSheet("Users");
    sheet.appendRow(["username", "password", "hwid", "status", "created_at"]);
  }

  var data = JSON.parse(e.postData.contents || "{}");
  var action = (data.action || "").toLowerCase();
  var username = (data.username || "").trim();
  var password = (data.password || "").trim();
  var hwid = (data.hwid || "").trim();

  if (!username || !password || !hwid) {
    return jsonOut({ ok: false, message: "Username, password, dan HWID wajib diisi" });
  }

  var rows = sheet.getDataRange().getValues();

  if (action === "register") {
    for (var i = 1; i < rows.length; i++) {
      if (String(rows[i][0]).trim().toLowerCase() === username.toLowerCase()) {
        return jsonOut({ ok: false, message: "Username sudah terdaftar!" });
      }
    }
    sheet.appendRow([username, password, hwid, "ACTIVE", new Date().toISOString()]);
    return jsonOut({ ok: true, message: "Registrasi berhasil!", username: username, hwid: hwid });
  }

  if (action === "login") {
    for (var i = 1; i < rows.length; i++) {
      if (String(rows[i][0]).trim().toLowerCase() === username.toLowerCase()) {
        if (String(rows[i][1]) !== password) {
          return jsonOut({ ok: false, message: "Password salah!" });
        }
        var rowStatus = String(rows[i][3] || "ACTIVE").toUpperCase();
        if (rowStatus !== "ACTIVE") {
          return jsonOut({ ok: false, message: "Akun diblokir / nonaktif (" + rowStatus + ")" });
        }
        var savedHwid = String(rows[i][2] || "").trim();
        if (!savedHwid) {
          sheet.getRange(i + 1, 3).setValue(hwid);
        } else if (savedHwid !== hwid) {
          return jsonOut({ ok: false, message: "HWID tidak cocok dengan perangkat terdaftar!" });
        }
        return jsonOut({ ok: true, message: "Login berhasil!", username: username, hwid: hwid });
      }
    }
    return jsonOut({ ok: false, message: "Username tidak ditemukan!" });
  }

  return jsonOut({ ok: false, message: "Action tidak dikenal" });
}

function jsonOut(obj) {
  return ContentService.createTextOutput(JSON.stringify(obj))
    .setMimeType(ContentService.MimeType.JSON);
}
