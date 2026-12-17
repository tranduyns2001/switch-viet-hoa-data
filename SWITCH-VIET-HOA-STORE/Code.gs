const PATCH_FOLDER_ID = "1RrdPwCnPq7Vli7xrpi6b_hNHrYW4WuZI";

// Độ dài tối đa của mô tả (app trên Switch có bộ nhớ đệm giới hạn cho mô tả)
const MAX_DESCRIPTION_CHARS = 200;

// Các trường: nếu lần cập nhật mới bị rỗng thì GIỮ giá trị cũ trên GitHub
const KEEP_OLD_IF_EMPTY = [
  "title_id",
  "cover",
  "genre",
  "author",
  "description",
  "description_vi",
  "release_date"
];

// Mỗi game có thể thêm "igdbId" (số ID trên igdb.com/games/...) để chọn
// ĐÚNG game khi tìm theo tên bị nhầm. Không bắt buộc.
const GAME_DATABASE = {
  "xenoblade-chronicles-1": {
    titleId: "0100FF500E34A000",
    name: "Xenoblade Chronicles: Definitive Edition",
    searchName: "Xenoblade Chronicles Definitive Edition",
    releaseYear: 2020
  },
  "xenoblade-chronicles-3": {
    titleId: "010074F013262000",
    name: "Xenoblade Chronicles 3",
    searchName: "Xenoblade Chronicles 3",
    releaseYear: 2022
  },
  "xenoblade-chronicles-2": {
    titleId: "0100E95004038000",
    name: "Xenoblade Chronicles 2",
    searchName: "Xenoblade Chronicles 2",
    releaseYear: 2017
  },
  "zelda-links-awakening": {
    titleId: "01006BB00C6F0000",
    name: "The Legend of Zelda: Link's Awakening",
    searchName: "The Legend of Zelda Link's Awakening",
    releaseYear: 2019
  },
  "zelda-botw": {
    titleId: "",
    name: "The Legend of Zelda: Breath of the Wild",
    searchName: "The Legend of Zelda Breath of the Wild"
  },
  "super-mario-odyssey": {
    titleId: "",
    name: "Super Mario Odyssey",
    searchName: "Super Mario Odyssey"
  },
  "animal-crossing": {
    titleId: "",
    name: "Animal Crossing: New Horizons",
    searchName: "Animal Crossing New Horizons"
  },
  "pokemon-legends": {
    titleId: "",
    name: "Pokemon Legends",
    searchName: "Pokemon Legends"
  }
};

// Các thể loại hợp lệ (trùng với bộ lọc trên trang chủ app)
const ALLOWED_GENRES = ["Hành động", "Nhập vai", "Mô phỏng", "Phiêu lưu", "Sinh tồn", "Khác"];

// Chuẩn hoá chữ người dùng nhập -> đúng tên thể loại ("" nếu không khớp)
function normalizeGenre_(text) {
  const key = String(text || "").toLowerCase()
    .replace(/đ/g, "d").normalize("NFD").replace(/[\u0300-\u036f]/g, "")
    .replace(/[^a-z]/g, "");
  if (!key) return "";
  for (let i = 0; i < ALLOWED_GENRES.length; i++) {
    const g = ALLOWED_GENRES[i].toLowerCase()
      .replace(/đ/g, "d").normalize("NFD").replace(/[\u0300-\u036f]/g, "")
      .replace(/[^a-z]/g, "");
    if (g === key) return ALLOWED_GENRES[i];
  }
  return "";
}

function getSettings() {
  const p = PropertiesService.getScriptProperties();
  const settings = {
    rawgKey: p.getProperty("RAWG_API_KEY"),
    // Ảnh bìa hộp game + mô tả lấy từ IGDB (đăng ký ở dev.twitch.tv/console)
    igdbClientId: p.getProperty("IGDB_CLIENT_ID"),
    igdbClientSecret: p.getProperty("IGDB_CLIENT_SECRET"),
    githubToken: p.getProperty("GITHUB_TOKEN"),
    repo: p.getProperty("GITHUB_REPO") ||
      "tranduyns2001/switch-viet-hoa-data",
    path: p.getProperty("GITHUB_FILE") || "games.json"
  };

  if (!settings.githubToken) {
    throw new Error("Thiếu GITHUB_TOKEN trong Script Properties.");
  }
  if (!settings.repo) {
    throw new Error("Thiếu GITHUB_REPO.");
  }
  return settings;
}

// URL web app vẫn trả JSON cho các lần kiểm tra thủ công.
function doGet(e) {
  // Chia se viet hoa tu app Switch: ?action=upload_init / upload_done
  if (e && e.parameter && e.parameter.action) {
    return handleShareAction_(e.parameter);
  }

  try {
    const settings = getSettings();
    const catalog = buildCatalog(settings);

    return ContentService
      .createTextOutput(JSON.stringify(catalog))
      .setMimeType(ContentService.MimeType.JSON);
  } catch (e) {
    return ContentService
      .createTextOutput(JSON.stringify({
        error: e.message,
        games: []
      }))
      .setMimeType(ContentService.MimeType.JSON);
  }
}

/*
   WEBHOOK TU DONG: GitHub goi ham nay moi khi ban Publish/Sua/Xoa release
   -> tu dong chay syncCatalogToGitHub, KHONG can vao Apps Script bam Run nua.

   CACH KIEN (lam 1 lan):
   1. Trong Script Properties (Project settings > Script properties), them:
        KEY: WEBHOOK_SECRET   VALUE: <tu sinh 1 chuoi dai, vd: xyzAbc123...>
   2. Deploy > New deployment > Web app > Execute as: Me, Who has access: Anyone
      -> copy URL (dang https://script.google.com/macros/s/.../exec)
   3. tren GitHub repo > Settings > Webhooks > Add webhook:
        Payload URL: <URL o buoc 2>
        Content type: application/json
        Secret:      <chuoi WEBHOOK_SECRET o buoc 1>
        Let me select events: chi tick "Releases"
   4. Them rule loc trong file .github hoặc dung nhu duoi day.
*/
function doPost(e) {
  try {
    // Chong nguoi khong co tham quyen goi lien tuc: kiem tra secret
    var expectedSecret = "";
    var props = PropertiesService.getScriptProperties();
    expectedSecret = props.getProperty("WEBHOOK_SECRET") || "";

    if (!expectedSecret) {
      return jsonOut({ ok: false, error: "Chua cai dat WEBHOOK_SECRET trong Script Properties" });
    }

    var signature = "";
    if (e && e.postData && e.postData.contents) {
      var payload = JSON.parse(e.postData.contents);

      /*
         GitHub gui header X-Hub-Signature-256 nhung Apps Script khong cho
         doc header trong doPost, nen bao mat bang cach gan ?secret=<WEBHOOK_SECRET>
         vao cuoi Payload URL. Ai khong biet chuoi nay thi goi cung bi tu choi.
      */
      var urlSecret = "";
      if (e.parameter && e.parameter.secret) urlSecret = e.parameter.secret;

      if (urlSecret !== expectedSecret) {
        return jsonOut({ ok: false, error: "Sai secret trong URL webhook" });
      }

      /*
         Apps Script khong lo dc header X-GitHub-Event cua GitHub, nen khi
         tao webhook phai them "&event=" vao cuoi Payload URL -> su kien nam
         trong gia tri cua tham do. Neu thieu thi mac dinh la "release".
      */
      var event = (e.parameters && e.parameters["event"])
        ? String(e.parameters["event"][0]) : "release";
      var action = payload.action || "";

      if (event === "release" &&
          (action === "published" || action === "edited" ||
           action === "deleted" || action === "unpublished")) {
        syncCatalogToGitHub();
        return jsonOut({ ok: true, synced: true, action: action });
      }

      return jsonOut({ ok: true, ignored: true, event: event, action: action });
    }

    return jsonOut({ ok: false, error: "Khong co du lieu POST" });
  } catch (err) {
    return jsonOut({ ok: false, error: String(err) });
  }
}

function jsonOut(obj) {
  return ContentService
    .createTextOutput(JSON.stringify(obj))
    .setMimeType(ContentService.MimeType.JSON);
}

// Chạy hàm này trong Apps Script để cập nhật games.json trên GitHub.
function syncCatalogToGitHub() {
  const settings = getSettings();
  const currentCatalog = buildCatalog(settings);
  const file = githubRequest(
    settings,
    "get",
    "/contents/" + encodeURIComponent(settings.path).replace(/%2F/g, "/")
  );

  if (!file || !file.sha) {
    throw new Error("Không đọc được games.json trên GitHub.");
  }

  // Đọc nội dung hiện tại và giữ lại các game cũ.
  const oldContent = Utilities.newBlob(
    Utilities.base64Decode(file.content.replace(/\n/g, ""))
  ).getDataAsString("UTF-8");

  const oldCatalog = JSON.parse(oldContent);
  const oldGames = Array.isArray(oldCatalog.games)
    ? oldCatalog.games
    : [];

  /*
     CHI GIU LAI GAME CO PATCH THAT SUOI (co file tren GitHub Release).
     Game "chi de cho vui" trong games.json cu (khong co patch_url hoac
     tro vao release da bi xoa) se bi loai khoi danh sach, tren app Switch
     cung mat theo. Gia tri cu van duoc dung de giu anh bia / mo ta khi
     game do tai up release lai.
  */
  // Danh sach release hien ton: id -> { patch_url, ... } (da loc draft/ten sai)
  const liveReleases = getGithubReleaseGames(settings);

  const oldById = {};
  oldGames.forEach(function(game) {
    if (game && game.id) {
      // Chuan hoa id cua (dau cach -> gach ngang) de khop voi id tu release
      const normId = String(game.id).replace(/\s+/g, "-");
      game.id = normId;
      if (!oldById[normId]) oldById[normId] = game;
    }
  });

  const finalGames = currentCatalog.games.map(function(game) {
    const old = oldById[game.id] || {};

    // Lay link tai tu release gan nhat cung id (phat hien release bi xoa/doi)
    const liveUrl = liveReleases[game.id] ? liveReleases[game.id].patch_url : "";
    const next = Object.assign({}, old, game);

    if (!liveUrl) return null;              // release khong con ton tai -> bo
    next.patch_url = liveUrl;               // ep dung link release hien tai

    KEEP_OLD_IF_EMPTY.forEach(function(key) {
      if (!next[key] && old[key]) next[key] = old[key];
    });

    return applyDefaults(next);
  }).filter(function(g) { return g !== null; });

  const output = {
    catalog_version: oldCatalog.catalog_version || 1,
    store_name: oldCatalog.store_name || "SWITCH VIET HOA STORE",
    updated_at: new Date().toISOString().slice(0, 10),
    games: finalGames
  };

  const path = "/contents/" +
    encodeURIComponent(settings.path).replace(/%2F/g, "/");

  const result = githubRequest(settings, "put", path, {
    message: "Auto-sync catalog tu GitHub Releases (chi giu game con file)",
    content: Utilities.base64Encode(
      Utilities.newBlob(
        JSON.stringify(output, null, 2),
        "application/json"
      ).getBytes()
    ),
    sha: file.sha
  });

  return {
    success: true,
    game_count: output.games.length,
    commit: result.commit && result.commit.sha
      ? result.commit.sha
      : ""
  };
}

// Giá trị mặc định khi vẫn chưa có mô tả
function applyDefaults(game) {
  if (!game.description) game.description = "Chưa có mô tả.";
  if (!game.description_vi) game.description_vi = game.description;
  return game;
}

/*
   Patch đặt tên file theo dạng <id>__v<phiên-bản>.zip/rar/7z
   (ví dụ: monopoly__v1.0.5.zip) — áp dụng cho cả GitHub Release lẫn Drive.

   Patch > 2 GB (giới hạn 1 file của GitHub Release): tách bằng 7-Zip
   ("Split to volumes") thành nhiều phần, giữ nguyên tên + thêm số phần:
     xenoblade-chronicles-2__v2.1.0.zip.001
     xenoblade-chronicles-2__v2.1.0.zip.002
   -> games.json chỉ ghi link phần .001; app (v1.16+) tự tải đủ các phần.
   Nhóm (4) = số phần ("001", "002"...), rỗng nếu là file đơn.
*/
const PATCH_FILE_PATTERN = /^(.+?)__v(.+?)\.(zip|rar|7z)(?:\.(\d{3}))?$/i;

/*
   NGUỒN DỮ LIỆU:
   - Mặc định chỉ dùng GitHub Releases (up file 1 lần ở đó là xong).
   - Muốn quay lại quét Google Drive làm nguồn dự phòng thì đổi thành true.
*/
const USE_DRIVE_AS_BACKUP = false;

function normalizeVersion(version) {
  return !version || /^unknown$/i.test(version)
    ? "Chưa xác định"
    : version;
}

/*
   NGUỒN CHÍNH: quét các Release trên repo GitHub.
   Mỗi Release có asset đúng dạng tên ở trên tính là một patch:
     - Tag release  = id game (viết thường, dấu cách thay bằng gạch ngang)
     - Tên asset    = <id>__v<phiên-bản>.zip/rar/7z
   Quy trình up patch mới (KHÔNG cần Google Drive nữa):
     1. Repo switch-viet-hoa-data -> Releases -> "Draft a new release"
     2. Tag = id game (vd zelda-totk), bấm "Create new tag on publish"
     3. Kéo-thả file patch đặt tên <id>__v<phiên-bản>.zip vào ô Attach binaries
     4. Bấm "Publish release" (bản Draft không tải được)
     5. Chạy syncCatalogToGitHub -> game vào danh sách với link GitHub
   Ảnh bìa + mô tả vẫn tự tra IGDB/RAWG theo tên/id game.
*/
function getGithubReleaseGames(settings) {
  const games = {};

  try {
    const releases = githubRequest(settings, "get", "/releases?per_page=100");

    if (Array.isArray(releases)) {
      releases.forEach(function(release) {
        // Bỏ qua bản nháp: link tải của Draft không dùng được
        if (release.draft) return;

        if (!release.assets) return;

        release.assets.forEach(function(asset) {
          const match = String(asset.name || "").match(PATCH_FILE_PATTERN);
          if (!match) return;

          // Patch nhiều phần: chỉ lấy phần .001 làm link tải, bỏ qua .002, .003...
          if (match[4] && match[4] !== "001") return;

          /*
             Chuan hoa id nhu quy tac dat tag: dau cach -> gach ngang.
             Vi du asset "switch sports__v1.5.0.zip" cung tinh la game
             "switch-sports", khong tao ra ban trung voi release cua no.
          */
          const id = match[1].toLowerCase().replace(/\s+/g, "-");

          // Mỗi game chỉ lấy 1 file (asset đầu tiên của release)
          if (games[id]) return;

          const info = GAME_DATABASE[id] || {};

          // Ban chia se tu cong dong: ten game luu trong body release
          const nameMatch = String(release.body || "")
            .match(/community-name:\s*(.+)/i);
          const communityName = nameMatch ? nameMatch[1].trim() : "";

          // The loai: dong "genre: ..." hoac "community-genre: ..." trong ghi chu release
          // (ban tu up Release cung co the them dong nay de chon the loai)
          const genreMatch = String(release.body || "")
            .match(/(?:community-)?genre:\s*(.+)/i);
          const releaseGenre = genreMatch ? normalizeGenre_(genreMatch[1]) : "";

          // Title ID + mo ta do nguoi dung chia se nhap (khong bat buoc)
          const tidMatch = String(release.body || "").match(/community-tid:\s*([0-9A-Fa-f]{16})/);
          const descMatch = String(release.body || "").match(/community-desc:\s*(.+)/i);
          const authorMatch = String(release.body || "").match(/(?:community-)?author:\s*(.+)/i);

          games[id] = {
            id: id,
            title_id: info.titleId || (tidMatch ? tidMatch[1].toUpperCase() : ""),
            name: info.name || communityName || id.replace(/-/g, " "),
            genre: normalizeGenre_(info.genre) || releaseGenre,
            description: descMatch ? descMatch[1].trim() : "",
            author: authorMatch ? authorMatch[1].trim().substring(0, 70) : "",
            version: normalizeVersion(match[2].trim()),
            status: "CO PATCH",
            patch_url: asset.browser_download_url
          };
        });
      });
    }
  } catch (e) {
    // Không đọc được danh sách release -> trả về rỗng (lần sync sau thử lại)
  }

  return games;
}

function buildCatalog(settings) {
  // 1. Game từ GitHub Releases (nguồn duy nhất khi USE_DRIVE_AS_BACKUP = false)
  const releaseMap = getGithubReleaseGames(settings);
  const games = Object.keys(releaseMap).map(function(id) {
    return releaseMap[id];
  });

  // 2. (Tuỳ chọn) Game còn nằm trên Drive - chi dung khi bat USE_DRIVE_AS_BACKUP
  if (USE_DRIVE_AS_BACKUP) {
    const folder = DriveApp.getFolderById(PATCH_FOLDER_ID);
    const files = folder.getFiles();

    while (files.hasNext()) {
      const file = files.next();
      const filename = file.getName();

      const match = filename.match(PATCH_FILE_PATTERN);
      if (!match) continue;

      const id = match[1].toLowerCase();

      /*
         So sánh với GitHub theo cùng quy tắc đặt tag (dấu cách -> gạch ngang)
         để game có file trên Drive lẫn GitHub không bị lấy hai lần.
         Riêng game CHỈ có trên Drive vẫn giữ nguyên id từ tên file.
      */
      const releaseKey = id.replace(/\s+/g, "-");

      if (releaseMap[releaseKey]) continue; // đã có trên GitHub, không lấy bản Drive

      const info = GAME_DATABASE[id] || {};

      games.push({
        id: id,
        title_id: info.titleId || "",
        name: info.name || id.replace(/-/g, " "),
        version: normalizeVersion(match[2].trim()),
        status: "CO PATCH",
        patch_url: "https://drive.google.com/uc?export=download&id=" +
          file.getId()
      });
    }
  }

  // 3. Chuan hoa id: dau cach -> gach ngang de KHOP voi tag release
  //    (id lay tu ten file tren Drive co the chua dau cach).
  games.forEach(function(game) {
    game.id = String(game.id || "").replace(/\s+/g, "-");
  });

  // 4. Anh bìa + mô tả (từ IGDB/RAWG) cho mọi game
  games.forEach(function(game) {
    const info = GAME_DATABASE[game.id] || {};
    const searchName = info.searchName || info.name || game.name;

    const extras = getGameExtras(
      searchName, info.releaseYear, settings, info.igdbId
    );

    game.cover = extras.cover || "";
    game.genre = game.genre || extras.genre || "";
    // Mo ta do nguoi dung nhap (ban chia se) uu tien hon IGDB
    const userDesc = game.description || "";
    game.description = userDesc || extras.description || "";
    game.description_vi = userDesc || extras.description_vi || "";
    game.release_date = extras.release_date || "";
  });

  return {
    games: games,
    source: "GitHub Releases + IGDB",
    updated: new Date().toISOString()
  };
}

function githubRequest(settings, method, path, payload) {
  const url = "https://api.github.com/repos/" +
    settings.repo + path;

  const options = {
    method: method,
    headers: {
      Authorization: "Bearer " + settings.githubToken,
      Accept: "application/vnd.github+json",
      "X-GitHub-Api-Version": "2022-11-28"
    },
    muteHttpExceptions: true
  };

  if (payload) {
    options.contentType = "application/json";
    options.payload = JSON.stringify(payload);
  }

  const response = UrlFetchApp.fetch(url, options);
  const code = response.getResponseCode();
  const body = response.getContentText();

  if (code < 200 || code >= 300) {
    throw new Error(
      "GitHub API lỗi HTTP " + code + ": " + body.slice(0, 500)
    );
  }

  return JSON.parse(body);
}

// ============================================================
// ẢNH BÌA + MÔ TẢ
// ============================================================

function getGameExtras(searchName, releaseYear, settings, igdbId) {
  const cache = CacheService.getScriptCache();
  // v3: thêm trường genre (thể loại) nên đổi khoá để bỏ cache cũ
  const cacheKey = "extras_v3_" +
    String(searchName).replace(/[^a-z0-9]/gi, "_").slice(0, 150) +
    "_" + (releaseYear || "any") + "_" + (igdbId || "");

  const saved = cache.get(cacheKey);
  if (saved) return JSON.parse(saved);

  let info = {};

  if (settings.igdbClientId && settings.igdbClientSecret) {
    info = getIgdbInfo(searchName, releaseYear, settings, igdbId);
  }

  let description = info.description || "";
  let releaseDate = info.release_date || "";

  // Dự phòng: IGDB không có thì lấy mô tả/ngày phát hành từ RAWG
  // (KHÔNG lấy ảnh RAWG vì đó là ảnh nền, không phải bìa hộp)
  if ((!description || !releaseDate) && settings.rawgKey) {
    const rawg = getRawgInfo(searchName, settings.rawgKey, releaseYear);
    description = description || rawg.description || "";
    releaseDate = releaseDate || rawg.release_date || "";
  }

  description = shortenText(description, MAX_DESCRIPTION_CHARS);

  let descriptionVi = "";

  if (description) {
    try {
      descriptionVi = shortenText(
        LanguageApp.translate(description, "en", "vi"),
        MAX_DESCRIPTION_CHARS + 40
      );
    } catch (e) {
      descriptionVi = "";
    }
  }

  const result = {
    cover: info.cover || "",
    genre: info.genre || "",
    description: description,
    description_vi: descriptionVi,
    release_date: releaseDate
  };

  // Chỉ lưu cache khi có dữ liệu, để lần sau còn thử lại nếu bị lỗi
  if (result.cover || result.description) {
    cache.put(cacheKey, JSON.stringify(result), 21600);
  }

  return result;
}

function getIgdbToken(settings, forceRefresh) {
  const p = PropertiesService.getScriptProperties();
  const cached = p.getProperty("IGDB_TOKEN");
  const expires = Number(p.getProperty("IGDB_TOKEN_EXP") || 0);

  if (!forceRefresh && cached && Date.now() < expires) return cached;

  const url = "https://id.twitch.tv/oauth2/token" +
    "?client_id=" + encodeURIComponent(settings.igdbClientId) +
    "&client_secret=" + encodeURIComponent(settings.igdbClientSecret) +
    "&grant_type=client_credentials";

  const response = UrlFetchApp.fetch(url, {
    method: "post",
    muteHttpExceptions: true
  });

  if (response.getResponseCode() !== 200) return "";

  const data = JSON.parse(response.getContentText());

  p.setProperty("IGDB_TOKEN", data.access_token);
  p.setProperty(
    "IGDB_TOKEN_EXP",
    String(Date.now() + (data.expires_in - 3600) * 1000)
  );

  return data.access_token;
}

function igdbSearch(gameName, settings, forceRefresh, igdbId) {
  const token = getIgdbToken(settings, forceRefresh);
  if (!token) return null;

  const fields = "fields name,summary,first_release_date,cover.image_id,genres.name,themes.name; ";

  const query = igdbId
    ? fields + "where id = " + Number(igdbId) + ";"
    : 'search "' + String(gameName).replace(/"/g, "") + '"; ' +
      fields +
      "where platforms = (130); " +   // 130 = Nintendo Switch
      "limit 20;";

  const response = UrlFetchApp.fetch("https://api.igdb.com/v4/games", {
    method: "post",
    headers: {
      "Client-ID": settings.igdbClientId,
      Authorization: "Bearer " + token
    },
    payload: query,
    muteHttpExceptions: true
  });

  Utilities.sleep(300); // IGDB giới hạn ~4 lần gọi/giây
  return response;
}

function getIgdbInfo(gameName, releaseYear, settings, igdbId) {
  let response = igdbSearch(gameName, settings, false, igdbId);

  // Token hết hạn -> lấy token mới rồi thử lại 1 lần
  if (response && response.getResponseCode() === 401) {
    response = igdbSearch(gameName, settings, true, igdbId);
  }

  if (!response || response.getResponseCode() !== 200) return {};

  let list;

  try {
    list = JSON.parse(response.getContentText());
  } catch (e) {
    return {};
  }

  if (!Array.isArray(list) || list.length === 0) return {};

  const game = pickIgdbGame(list, gameName, releaseYear);

  return {
    cover: game.cover && game.cover.image_id
      ? "https://images.igdb.com/igdb/image/upload/t_cover_big/" +
        game.cover.image_id + ".jpg"
      : "",
    description: cleanText(game.summary),
    genre: mapGenreVi(game),
    release_date: game.first_release_date
      ? Utilities.formatDate(
          new Date(game.first_release_date * 1000),
          "UTC",
          "yyyy-MM-dd"
        )
      : ""
  };
}

/*
   Gộp thể loại/chủ đề của IGDB về các nhóm hiển thị trên chip của app:
   Hành động | Nhập vai | Mô phỏng | Phiêu lưu | Sinh tồn | Khác
   (IGDB không có thể loại "sinh tồn" - nó nằm trong "themes".)
*/
function mapGenreVi(game) {
  const names = []
    .concat(game.themes || [], game.genres || [])
    .map(function(item) { return String(item && item.name || "").toLowerCase(); })
    .filter(function(name) { return name; });

  if (names.length === 0) return "";

  function has(pattern) {
    return names.some(function(name) { return pattern.test(name); });
  }

  if (has(/survival/)) return "Sinh tồn";
  if (has(/role-playing|rpg/)) return "Nhập vai";
  if (has(/simulator/)) return "Mô phỏng";
  if (has(/shooter|fighting|hack and slash|beat 'em up|platform|arcade/)) return "Hành động";
  if (has(/adventure|point-and-click|visual novel/)) return "Phiêu lưu";

  return "Khác";
}

// Bỏ dấu, chữ thường, bỏ ký tự đặc biệt để so sánh tên game
function normalizeName(value) {
  return String(value || "")
    .normalize("NFD")
    .replace(/[\u0300-\u036f]/g, "")
    .toLowerCase()
    .replace(/[^a-z0-9]/g, "");
}

// Chọn đúng game trong danh sách IGDB trả về.
// Vì sao cần: tìm "Link's Awakening" còn ra cả bản Dreamer Edition / bộ sưu tập
// (mô tả kiểu "This edition includes...") nên không thể lấy kết quả đầu tiên.
function pickIgdbGame(list, gameName, releaseYear) {
  const wanted = normalizeName(gameName);
  const editionWords = /edition|bundle|collector|collection|pack|deluxe|soundtrack|dlc|season pass|upgrade/i;
  const wantsEdition = editionWords.test(gameName);

  function score(item) {
    let points = 0;
    const name = normalizeName(item.name);

    if (name === wanted) {
      points += 100;                       // trùng tên hoàn toàn
    } else if (name.indexOf(wanted) === 0 || wanted.indexOf(name) === 0) {
      points += 40;                        // tên gần giống
    }

    if (!wantsEdition && editionWords.test(item.name || "")) points -= 60;
    if (!wantsEdition && /^this (edition|bundle|pack|collection)/i.test(item.summary || "")) points -= 60;

    if (item.cover && item.cover.image_id) points += 20;
    if (item.summary) points += 5;

    if (releaseYear && item.first_release_date &&
        new Date(item.first_release_date * 1000).getUTCFullYear() ===
          Number(releaseYear)) {
      points += 30;                        // đúng năm phát hành
    }

    // Cùng điểm thì ưu tiên tên ngắn hơn (thường là bản chính)
    points -= Math.min((item.name || "").length, 100) / 100;

    return points;
  }

  let best = list[0];
  let bestScore = -Infinity;

  list.forEach(function(item) {
    const value = score(item);

    if (value > bestScore) {
      best = item;
      bestScore = value;
    }
  });

  return best;
}

function getRawgInfo(gameName, apiKey, releaseYear) {
  const cache = CacheService.getScriptCache();
  const cacheKey = "rawg_" +
    gameName.replace(/[^a-z0-9]/gi, "_") +
    "_" + (releaseYear || "any");

  const saved = cache.get(cacheKey);
  if (saved) return JSON.parse(saved);

  const url = "https://api.rawg.io/api/games?key=" +
    encodeURIComponent(apiKey) +
    "&search=" + encodeURIComponent(gameName) +
    "&page_size=20";

  const response = UrlFetchApp.fetch(url, {
    muteHttpExceptions: true
  });

  if (response.getResponseCode() !== 200) return {};

  const data = JSON.parse(response.getContentText());
  if (!data.results || data.results.length === 0) return {};

  let game = data.results[0];

  if (releaseYear) {
    const correct = data.results.find(function(item) {
      return item.released &&
        item.released.substring(0, 4) === String(releaseYear);
    });
    if (correct) game = correct;
  }

  let description = "";

  if (game.slug) {
    const detailUrl = "https://api.rawg.io/api/games/" +
      encodeURIComponent(game.slug) +
      "?key=" + encodeURIComponent(apiKey);

    const detailResponse = UrlFetchApp.fetch(detailUrl, {
      muteHttpExceptions: true
    });

    if (detailResponse.getResponseCode() === 200) {
      const detail = JSON.parse(detailResponse.getContentText());
      description = detail.description_raw || "";
    }
  }

  const result = {
    cover: game.background_image || "",
    description: cleanText(description),
    release_date: game.released || ""
  };

  cache.put(cacheKey, JSON.stringify(result), 21600);
  return result;
}

function cleanText(value) {
  return String(value || "")
    .replace(/<[^>]*>/g, " ")
    .replace(/[\r\n\t]+/g, " ")
    .replace(/\s+/g, " ")
    .trim();
}

// Cắt mô tả ở cuối câu gần nhất (không cắt giữa chừng)
function shortenText(value, max) {
  const text = cleanText(value);

  if (text.length <= max) return text;

  const cut = text.slice(0, max);
  const lastSentence = Math.max(
    cut.lastIndexOf(". "),
    cut.lastIndexOf("! "),
    cut.lastIndexOf("? ")
  );

  if (lastSentence > 60) return cut.slice(0, lastSentence + 1);

  return cut.replace(/\s+\S*$/, "") + "...";
}

// Dùng khi tìm theo tên bị nhầm game: sửa tên bên dưới rồi chạy hàm này.
// Nhật ký thực thi sẽ liệt kê "id | tên | năm" -> chép id vào igdbId trong GAME_DATABASE.
function listIgdbCandidates() {
  const settings = getSettings();
  const response = igdbSearch("The Legend of Zelda Link's Awakening", settings, false);
  const list = JSON.parse(response.getContentText());

  list.forEach(function(g) {
    const year = g.first_release_date
      ? new Date(g.first_release_date * 1000).getUTCFullYear()
      : "?";
    Logger.log(g.id + " | " + g.name + " | " + year);
  });
}


// ============================================================
// CHIA SE VIET HOA TU APP SWITCH (tab "Chia Sẻ Việt Hóa")
// ============================================================
/*
   Quy trinh:
   1. App xin phep (upload_init) -> Apps Script tao phien upload Google Drive
      (chi dung de LUU TAM, khong ai tai tu day).
   2. App day file len Drive, roi bao upload_done.
   3. Apps Script goi workflow "publish-patch.yml" tren GitHub (xem file
      publish-patch.yml). Workflow tai file tu Drive, dang Release (id game = tag)
      -> tai cuc nhanh, roi bao lai Apps Script de xoa ban tam va chay
      syncCatalogToGitHub -> game hien o Kho Viet Hoa.
   YEU CAU: GITHUB_TOKEN can quyen Actions (read & write) + Contents (write).

   KIEM DUYET:
   - AUTO_PUBLISH_SUBMISSIONS = false (mac dinh): file nam trong thu muc Drive
     "SWITCH-VIET-HOA-CHO-DUYET". Ban xem roi chay publishPendingSubmissions()
     de dang tat ca; khong muon thi xoa file trong thu muc do.
   - Doi thanh true: file nguoi dung gui duoc dang len Kho ngay lap tuc.
*/
const AUTO_PUBLISH_SUBMISSIONS = false;
const MAX_SUBMIT_MB = 1024;        // 1 GB (GitHub Release toi da 2 GB)
const MAX_SUBMITS_PER_DAY = 30;    // chong spam
const SUBMIT_FOLDER_NAME = "SWITCH-VIET-HOA-CHO-DUYET";

function getPendingFolder_() {
  const props = PropertiesService.getScriptProperties();
  const id = props.getProperty("PENDING_FOLDER_ID");

  if (id) {
    try { return DriveApp.getFolderById(id); } catch (err) {}
  }

  const folder = DriveApp.createFolder(SUBMIT_FOLDER_NAME);
  props.setProperty("PENDING_FOLDER_ID", folder.getId());
  return folder;
}

function slugify_(text) {
  return String(text || "")
    .toLowerCase()
    .replace(/đ/g, "d")
    .normalize("NFD")
    .replace(/[\u0300-\u036f]/g, "")
    .replace(/[^a-z0-9]+/g, "-")
    .replace(/^-+|-+$/g, "")
    .substring(0, 60);
}

function handleShareAction_(p) {
  const lock = LockService.getScriptLock();

  try {
    lock.waitLock(20000);

    if (p.action === "upload_init") return shareInit_(p);
    if (p.action === "upload_done") return shareDone_(p);
    if (p.action === "publish_done") return publishDone_(p);
    if (p.action === "approve" || p.action === "reject") return moderateFromLink_(p);

    return jsonOut({ ok: false, error: "Yeu cau khong hop le" });
  } catch (err) {
    return jsonOut({ ok: false, error: "Loi may chu: " + String(err).slice(0, 150) });
  } finally {
    try { lock.releaseLock(); } catch (e2) {}
  }
}

function shareInit_(p) {
  const props = PropertiesService.getScriptProperties();
  const displayName = String(p.name || "").replace(/[\r\n]/g, " ").trim().substring(0, 80);
  const id = slugify_(displayName);
  let ver = String(p.ver || "1.0").replace(/[^0-9A-Za-z._-]/g, "").substring(0, 20);
  const ext = String(p.ext || "").toLowerCase();
  const size = Number(p.size || 0);

  if (!id) return jsonOut({ ok: false, error: "Ten game khong hop le" });
  if (!ver) ver = "1.0";
  if (["zip", "7z", "rar"].indexOf(ext) < 0) {
    return jsonOut({ ok: false, error: "Chi nhan file .zip / .7z / .rar" });
  }
  if (!(size > 0) || size > MAX_SUBMIT_MB * 1024 * 1024) {
    return jsonOut({ ok: false, error: "File phai nho hon " + MAX_SUBMIT_MB + " MB" });
  }

  // Gioi han so luot gui moi ngay
  const today = Utilities.formatDate(new Date(), "Asia/Ho_Chi_Minh", "yyyyMMdd");
  let count = 0;
  if (props.getProperty("SUBMIT_DAY") === today) {
    count = Number(props.getProperty("SUBMIT_COUNT") || 0);
  }
  if (count >= MAX_SUBMITS_PER_DAY) {
    return jsonOut({ ok: false, error: "Hom nay da nhan qua nhieu file, thu lai ngay mai" });
  }

  // Khong ghi de game da co tren Kho hoac dang cho duyet
  const settings = getSettings();
  const live = getGithubReleaseGames(settings);
  if (live[id]) {
    return jsonOut({ ok: false, error: "Game nay da co tren Kho Viet Hoa" });
  }
  const pending = getPendingFolder_().getFiles();
  while (pending.hasNext()) {
    const m = pending.next().getName().match(PATCH_FILE_PATTERN);
    if (m && m[1] === id) {
      return jsonOut({ ok: false, error: "Game nay dang cho duyet" });
    }
  }

  const fileName = id + "__v" + ver + "." + ext;

  const res = UrlFetchApp.fetch(
    "https://www.googleapis.com/upload/drive/v3/files?uploadType=resumable&supportsAllDrives=true",
    {
      method: "post",
      contentType: "application/json; charset=UTF-8",
      headers: {
        Authorization: "Bearer " + ScriptApp.getOAuthToken(),
        "X-Upload-Content-Length": String(size)
      },
      payload: JSON.stringify({
        name: fileName,
        parents: [getPendingFolder_().getId()]
      }),
      muteHttpExceptions: true
    }
  );

  const headers = res.getHeaders();
  const location = headers["Location"] || headers["location"];

  if (res.getResponseCode() !== 200 || !location) {
    return jsonOut({ ok: false, error: "Khong tao duoc phien upload (" + res.getResponseCode() + ")" });
  }

  props.setProperty("SUBMIT_DAY", today);
  props.setProperty("SUBMIT_COUNT", String(count + 1));
  props.setProperty("SUBMIT_NAME_" + fileName, displayName);
  const genre = normalizeGenre_(p.genre);
  if (genre) props.setProperty("SUBMIT_GENRE_" + fileName, genre);

  // Title ID (16 ky tu hex) va mo ta ngan: khong bat buoc
  const tid = String(p.tid || "").toUpperCase().replace(/[^0-9A-F]/g, "");
  if (tid.length === 16) props.setProperty("SUBMIT_TID_" + fileName, tid);

  let desc = String(p.desc || "").replace(/[\r\n\t]+/g, " ").replace(/\s+/g, " ").trim();
  if (desc.length > 120) desc = desc.substring(0, 120).trim();
  if (desc) props.setProperty("SUBMIT_DESC_" + fileName, desc);

  // Tac gia viet hoa (khong bat buoc), hien tren kho game
  let author = String(p.author || "").replace(/[\r\n\t]+/g, " ").replace(/\s+/g, " ").trim();
  if (author.length > 60) author = author.substring(0, 60).trim();
  if (author) props.setProperty("SUBMIT_AUTHOR_" + fileName, author);

  return jsonOut({ ok: true, upload_url: location, file_name: fileName });
}

function shareDone_(p) {
  const fileName = String(p.file || "");
  const m = fileName.match(PATCH_FILE_PATTERN);

  if (!m) return jsonOut({ ok: false, error: "Ten file khong hop le" });

  const files = getPendingFolder_().getFilesByName(fileName);

  if (!files.hasNext()) {
    return jsonOut({ ok: false, error: "Chua thay file tren may chu, hay gui lai" });
  }

  const file = files.next();

  if (file.getSize() > MAX_SUBMIT_MB * 1024 * 1024) {
    file.setTrashed(true);
    return jsonOut({ ok: false, error: "File qua lon" });
  }

  if (AUTO_PUBLISH_SUBMISSIONS) {
    publishSubmission_(file);
    return jsonOut({ ok: true, message: "Đã gửi xong! Bản việt hóa sẽ hiện ở Kho sau khoảng 1-2 phút." });
  }

  notifySubmission_(file);

  return jsonOut({ ok: true, message: "Đã gửi xong! Bản việt hóa sẽ hiện ở Kho sau khi được duyệt." });
}

/* ---- Thong bao qua email khi co nguoi gui file cho duyet ----
   Gui toi NOTIFY_EMAIL (Script Properties) hoac email chu tai khoan Apps Script.
   Email co 2 link: DUYET (dang len Kho) va TU CHOI (xoa file). */
function notifySubmission_(file) {
  try {
    const props = PropertiesService.getScriptProperties();
    const to = props.getProperty("NOTIFY_EMAIL") || Session.getEffectiveUser().getEmail();

    if (!to) return;

    const fileName = file.getName();
    const secret = props.getProperty("WEBHOOK_SECRET") || "";
    const base = ScriptApp.getService().getUrl();
    const q = "?file=" + encodeURIComponent(fileName) + "&secret=" + encodeURIComponent(secret);
    const get = function(k) { return props.getProperty(k + fileName) || "(không có)"; };
    const sizeMb = (file.getSize() / 1048576).toFixed(1);

    const body =
      "Có người vừa gửi bản việt hóa, đang chờ bạn duyệt:\n\n" +
      "Tên game: " + get("SUBMIT_NAME_") + "\n" +
      "File: " + fileName + " (" + sizeMb + " MB)\n" +
      "Thể loại: " + get("SUBMIT_GENRE_") + "\n" +
      "Tác giả: " + get("SUBMIT_AUTHOR_") + "\n" +
      "Title ID: " + get("SUBMIT_TID_") + "\n" +
      "Mô tả: " + get("SUBMIT_DESC_") + "\n\n" +
      "Xem/tải file trên Drive để kiểm tra:\n" + file.getUrl() + "\n\n" +
      "DUYỆT (đăng lên Kho):\n" + base + q + "&action=approve\n\n" +
      "TỪ CHỐI (xóa file):\n" + base + q + "&action=reject\n";

    MailApp.sendEmail(to, "[Việt Hóa Store] Có bản việt hóa mới chờ duyệt: " + get("SUBMIT_NAME_"), body);
  } catch (err) {
    // Khong gui duoc email thi van nhan file binh thuong
  }
}

// Bam link DUYET / TU CHOI trong email
function moderateFromLink_(p) {
  const secret = PropertiesService.getScriptProperties().getProperty("WEBHOOK_SECRET") || "";

  if (!secret || String(p.secret || "") !== secret) {
    return ContentService.createTextOutput("Sai secret");
  }

  const fileName = String(p.file || "");

  if (!PATCH_FILE_PATTERN.test(fileName)) {
    return ContentService.createTextOutput("Ten file khong hop le");
  }

  const files = getPendingFolder_().getFilesByName(fileName);

  if (!files.hasNext()) {
    return ContentService.createTextOutput("Khong thay file (co the da duoc duyet hoac xoa roi)");
  }

  const file = files.next();

  if (p.action === "reject") {
    file.setTrashed(true);

    const props = PropertiesService.getScriptProperties();
    ["NAME_", "GENRE_", "TID_", "DESC_", "AUTHOR_"].forEach(function(k) {
      props.deleteProperty("SUBMIT_" + k + fileName);
    });

    return ContentService.createTextOutput("Đã từ chối và xóa: " + fileName);
  }

  publishSubmission_(file);

  return ContentService.createTextOutput(
    "Đã duyệt: " + fileName + ". Bản việt hóa sẽ hiện ở Kho sau khoảng 1-2 phút."
  );
}

// CHAY 1 LAN de cap quyen gui email (va thu xem email co toi khong)
function testNotifyEmail() {
  const to = PropertiesService.getScriptProperties().getProperty("NOTIFY_EMAIL") ||
    Session.getEffectiveUser().getEmail();

  MailApp.sendEmail(to, "[Việt Hóa Store] Thử thông báo", "Nếu bạn nhận được email này thì thông báo đã hoạt động.");
  Logger.log("Da gui email thu toi " + to);
}

// Dua 1 file cho duyet len GitHub Release: Apps Script KHONG tu upload (gioi han 50MB)
// ma goi workflow publish-patch.yml; GitHub Actions tai file tu Drive va dang Release.
function publishSubmission_(file) {
  const settings = getSettings();
  const fileName = file.getName();
  const m = fileName.match(PATCH_FILE_PATTERN);

  if (!m) throw new Error("Ten file sai dinh dang: " + fileName);

  const props = PropertiesService.getScriptProperties();
  const displayName = props.getProperty("SUBMIT_NAME_" + fileName) ||
    m[1].replace(/-/g, " ");

  // GitHub Actions tai file bang link cong khai (chi nguoi co link)
  file.setSharing(DriveApp.Access.ANYONE_WITH_LINK, DriveApp.Permission.VIEW);

  const res = UrlFetchApp.fetch(
    "https://api.github.com/repos/" + settings.repo +
      "/actions/workflows/publish-patch.yml/dispatches",
    {
      method: "post",
      contentType: "application/json",
      headers: {
        Authorization: "Bearer " + settings.githubToken,
        Accept: "application/vnd.github+json",
        "X-GitHub-Api-Version": "2022-11-28"
      },
      payload: JSON.stringify({
        ref: "main",
        inputs: {
          drive_id: file.getId(),
          file_name: fileName,
          display_name: displayName
        }
      }),
      muteHttpExceptions: true
    }
  );

  if (res.getResponseCode() !== 204) {
    throw new Error("Goi workflow loi HTTP " + res.getResponseCode() + ": " +
      res.getContentText().slice(0, 200));
  }
  // File tam tren Drive se duoc xoa khi workflow bao xong (action=publish_done)
}

// Workflow goi lai khi da dang Release xong: xoa ban tam + cap nhat games.json
function publishDone_(p) {
  const expected = PropertiesService.getScriptProperties()
    .getProperty("WEBHOOK_SECRET") || "";

  if (!expected || p.secret !== expected) {
    return jsonOut({ ok: false, error: "Sai secret" });
  }

  const fileName = String(p.file || "");
  const files = getPendingFolder_().getFilesByName(fileName);

  while (files.hasNext()) files.next().setTrashed(true);

  const props = PropertiesService.getScriptProperties();
  const genre = props.getProperty("SUBMIT_GENRE_" + fileName) || "";
  const tid = props.getProperty("SUBMIT_TID_" + fileName) || "";
  const desc = props.getProperty("SUBMIT_DESC_" + fileName) || "";
  const author = props.getProperty("SUBMIT_AUTHOR_" + fileName) || "";
  const m = fileName.match(PATCH_FILE_PATTERN);

  // Ghi the loai / Title ID / mo ta vao ghi chu release de syncCatalog doc duoc
  if ((genre || tid || desc || author) && m) {
    try {
      const settings = getSettings();
      const release = githubRequest(settings, "get", "/releases/tags/" + encodeURIComponent(m[1]));
      let body = String(release.body || "");
      if (genre && !/community-genre:/i.test(body)) body += "\ncommunity-genre: " + genre;
      if (tid && !/community-tid:/i.test(body)) body += "\ncommunity-tid: " + tid;
      if (desc && !/community-desc:/i.test(body)) body += "\ncommunity-desc: " + desc;
      if (author && !/community-author:/i.test(body)) body += "\ncommunity-author: " + author;
      githubRequest(settings, "patch", "/releases/" + release.id, { body: body });
    } catch (err) {
      // Khong ghi duoc thi van dang game (thong tin se lay tu IGDB)
    }
  }

  props.deleteProperty("SUBMIT_NAME_" + fileName);
  props.deleteProperty("SUBMIT_GENRE_" + fileName);
  props.deleteProperty("SUBMIT_TID_" + fileName);
  props.deleteProperty("SUBMIT_DESC_" + fileName);
  props.deleteProperty("SUBMIT_AUTHOR_" + fileName);

  syncCatalogToGitHub();

  return jsonOut({ ok: true });
}

// BAN CHAY HAM NAY sau khi xem file trong thu muc "SWITCH-VIET-HOA-CHO-DUYET"
function publishPendingSubmissions() {
  const files = getPendingFolder_().getFiles();
  const results = [];

  while (files.hasNext()) {
    const file = files.next();

    try {
      publishSubmission_(file);
      results.push("Da gui lenh dang: " + file.getName());
    } catch (err) {
      results.push("LOI " + file.getName() + ": " + err);
    }
  }

  Logger.log(results.join("\n") || "Khong co file nao cho duyet");
}
