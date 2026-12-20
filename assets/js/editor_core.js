// editor_core.js : Responder 跨平台题目编辑器纯逻辑核心（SHA-256、魔数校验、旧 .txt 导入、本地查重、schema_version=1 .zip 读写）
// 兼容浏览器 file://（无 ES module import，支持纯 JS SHA-256 回退）与 Node.js 单元测试。

(function (global) {
    "use strict";

    var SCHEMA_VERSION = 1;
    var LIMITS = {
        IMAGE_MAX_BYTES: 10 * 1024 * 1024,
        AUDIO_MAX_BYTES: 50 * 1024 * 1024,
        PACKAGE_MAX_BYTES: 1024 * 1024 * 1024,
        CHUNK_BYTES: 4 * 1024 * 1024,
        CONTENT_MAX_BYTES: 16384,
        TEXT_MAX_BYTES: 4096,
        NOTES_MAX_BYTES: 8192,
        TAG_MAX_BYTES: 64,
        TAG_MAX_COUNT: 16,
        AUTHOR_MAX_BYTES: 64,
        UID_MAX_BYTES: 64
    };

    var IMAGE_EXTS = { png: true, jpg: true, webp: true, gif: true };
    var AUDIO_EXTS = { mp3: true, wav: true, ogg: true, m4a: true };
    var MIME_BY_EXT = {
        png: "image/png",
        jpg: "image/jpeg",
        webp: "image/webp",
        gif: "image/gif",
        mp3: "audio/mpeg",
        wav: "audio/wav",
        ogg: "audio/ogg",
        m4a: "audio/mp4"
    };
    var MEDIA_FILENAME_RE = /^[0-9a-f]{64}\.(png|jpg|jpeg|webp|gif|mp3|wav|ogg|m4a)$/;
    var SHA256_RE = /^[0-9a-f]{64}$/;

    function utf8Bytes(str) {
        if (typeof TextEncoder === "function") {
            return new TextEncoder().encode(String(str == null ? "" : str));
        }
        var s = unescape(encodeURIComponent(String(str == null ? "" : str)));
        var out = new Uint8Array(s.length);
        for (var i = 0; i < s.length; i++) out[i] = s.charCodeAt(i);
        return out;
    }

    function utf8Decode(bytes) {
        if (typeof TextDecoder === "function") {
            return new TextDecoder("utf-8", { fatal: false }).decode(bytes);
        }
        var s = "";
        for (var i = 0; i < bytes.length; i++) s += String.fromCharCode(bytes[i]);
        return decodeURIComponent(escape(s));
    }

    function byteLengthUtf8(str) {
        return utf8Bytes(str).length;
    }

    function bytesToHex(bytes) {
        var hex = "0123456789abcdef";
        var out = "";
        for (var i = 0; i < bytes.length; i++) {
            var b = bytes[i];
            out += hex[(b >> 4) & 0x0f] + hex[b & 0x0f];
        }
        return out;
    }

    // Pure-JS SHA-256 (FIPS 180-4) fallback for file:// / insecure contexts
    var K256 = new Uint32Array([
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
    ]);

    function rotr(x, n) { return (x >>> n) | (x << (32 - n)); }

    function sha256HexSync(data) {
        var bytes = data instanceof Uint8Array ? data : new Uint8Array(data);
        var len = bytes.length;
        var bitLenHi = Math.floor((len * 8) / 0x100000000);
        var bitLenLo = (len * 8) >>> 0;
        var padLen = ((len + 9 + 63) & ~63);
        var buf = new Uint8Array(padLen);
        buf.set(bytes, 0);
        buf[len] = 0x80;
        var dv = new DataView(buf.buffer);
        dv.setUint32(padLen - 8, bitLenHi, false);
        dv.setUint32(padLen - 4, bitLenLo, false);

        var h0 = 0x6a09e667, h1 = 0xbb67ae85, h2 = 0x3c6ef372, h3 = 0xa54ff53a;
        var h4 = 0x510e527f, h5 = 0x9b05688c, h6 = 0x1f83d9ab, h7 = 0x5be0cd19;
        var w = new Uint32Array(64);

        for (var off = 0; off < padLen; off += 64) {
            for (var i = 0; i < 16; i++) w[i] = dv.getUint32(off + i * 4, false);
            for (var j = 16; j < 64; j++) {
                var s0 = rotr(w[j - 15], 7) ^ rotr(w[j - 15], 18) ^ (w[j - 15] >>> 3);
                var s1 = rotr(w[j - 2], 17) ^ rotr(w[j - 2], 19) ^ (w[j - 2] >>> 10);
                w[j] = (w[j - 16] + s0 + w[j - 7] + s1) >>> 0;
            }
            var a = h0, b = h1, c = h2, d = h3, e = h4, f = h5, g = h6, h = h7;
            for (var k = 0; k < 64; k++) {
                var S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
                var ch = (e & f) ^ ((~e) & g);
                var temp1 = (h + S1 + ch + K256[k] + w[k]) >>> 0;
                var S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
                var maj = (a & b) ^ (a & c) ^ (b & c);
                var temp2 = (S0 + maj) >>> 0;
                h = g; g = f; f = e; e = (d + temp1) >>> 0;
                d = c; c = b; b = a; a = (temp1 + temp2) >>> 0;
            }
            h0 = (h0 + a) >>> 0; h1 = (h1 + b) >>> 0; h2 = (h2 + c) >>> 0; h3 = (h3 + d) >>> 0;
            h4 = (h4 + e) >>> 0; h5 = (h5 + f) >>> 0; h6 = (h6 + g) >>> 0; h7 = (h7 + h) >>> 0;
        }
        var out = new Uint8Array(32);
        var odv = new DataView(out.buffer);
        odv.setUint32(0, h0, false); odv.setUint32(4, h1, false); odv.setUint32(8, h2, false); odv.setUint32(12, h3, false);
        odv.setUint32(16, h4, false); odv.setUint32(20, h5, false); odv.setUint32(24, h6, false); odv.setUint32(28, h7, false);
        return bytesToHex(out);
    }

    function sha256Hex(data) {
        var bytes = data instanceof Uint8Array ? data : new Uint8Array(data);
        if (global.crypto && global.crypto.subtle && typeof global.crypto.subtle.digest === "function") {
            try {
                return global.crypto.subtle.digest("SHA-256", bytes).then(function (ab) {
                    return bytesToHex(new Uint8Array(ab));
                }, function () {
                    return sha256HexSync(bytes);
                });
            } catch (e) {
                return Promise.resolve(sha256HexSync(bytes));
            }
        }
        return Promise.resolve(sha256HexSync(bytes));
    }

    function generateUuidV4() {
        if (global.crypto && typeof global.crypto.randomUUID === "function") {
            try { return global.crypto.randomUUID().toLowerCase(); } catch (e) { }
        }
        var bytes = new Uint8Array(16);
        if (global.crypto && typeof global.crypto.getRandomValues === "function") {
            global.crypto.getRandomValues(bytes);
        } else {
            for (var i = 0; i < 16; i++) bytes[i] = Math.floor(Math.random() * 256);
        }
        bytes[6] = (bytes[6] & 0x0f) | 0x40;
        bytes[8] = (bytes[8] & 0x3f) | 0x80;
        var h = bytesToHex(bytes);
        return h.slice(0, 8) + "-" + h.slice(8, 12) + "-" + h.slice(12, 16) + "-" + h.slice(16, 20) + "-" + h.slice(20);
    }

    function normalizeExtension(nameOrExt) {
        var s = String(nameOrExt || "");
        var slash = Math.max(s.lastIndexOf("/"), s.lastIndexOf("\\"));
        if (slash >= 0) s = s.slice(slash + 1);
        var dot = s.lastIndexOf(".");
        if (dot >= 0) s = s.slice(dot + 1);
        s = s.toLowerCase();
        return s === "jpeg" ? "jpg" : s;
    }

    function isImageExt(ext) { return !!IMAGE_EXTS[normalizeExtension(ext)]; }
    function isAudioExt(ext) { return !!AUDIO_EXTS[normalizeExtension(ext)]; }
    function isAllowedExt(ext) { return isImageExt(ext) || isAudioExt(ext); }
    function isValidMediaFilename(name) { return MEDIA_FILENAME_RE.test(String(name || "")); }
    function mimeForExt(ext) { return MIME_BY_EXT[normalizeExtension(ext)] || "application/octet-stream"; }

    function maxBytesForExt(ext) {
        if (isImageExt(ext)) return LIMITS.IMAGE_MAX_BYTES;
        if (isAudioExt(ext)) return LIMITS.AUDIO_MAX_BYTES;
        return 0;
    }

    function matchAscii(bytes, offset, str) {
        if (bytes.length < offset + str.length) return false;
        for (var i = 0; i < str.length; i++) {
            if (bytes[offset + i] !== str.charCodeAt(i)) return false;
        }
        return true;
    }

    function sniffMediaExtension(data) {
        var bytes = data instanceof Uint8Array ? data : new Uint8Array(data);
        if (bytes.length < 4) return null;
        if (bytes.length >= 8 &&
            bytes[0] === 0x89 && bytes[1] === 0x50 && bytes[2] === 0x4e && bytes[3] === 0x47 &&
            bytes[4] === 0x0d && bytes[5] === 0x0a && bytes[6] === 0x1a && bytes[7] === 0x0a) {
            return "png";
        }
        if (bytes[0] === 0xff && bytes[1] === 0xd8 && bytes[2] === 0xff) return "jpg";
        if (matchAscii(bytes, 0, "GIF87a") || matchAscii(bytes, 0, "GIF89a")) return "gif";
        if (bytes.length >= 12 && matchAscii(bytes, 0, "RIFF")) {
            if (matchAscii(bytes, 8, "WEBP")) return "webp";
            if (matchAscii(bytes, 8, "WAVE")) return "wav";
            return null;
        }
        if (matchAscii(bytes, 0, "OggS")) return "ogg";
        if (bytes.length >= 12 && matchAscii(bytes, 4, "ftyp")) {
            var brands = ["M4A ", "M4B ", "M4P ", "mp42", "mp41", "isom", "iso2"];
            for (var i = 0; i < brands.length; i++) {
                if (matchAscii(bytes, 8, brands[i])) return "m4a";
            }
            return null;
        }
        if (bytes.length >= 10 && matchAscii(bytes, 0, "ID3") && bytes[3] >= 2 && bytes[3] <= 4 && bytes[4] !== 0xff) {
            return "mp3";
        }
        if (bytes[0] === 0xff && (bytes[1] & 0xe0) === 0xe0) {
            var ver = (bytes[1] >> 3) & 0x03;
            var layer = (bytes[1] >> 1) & 0x03;
            var bitrate = (bytes[2] >> 4) & 0x0f;
            var sample = (bytes[2] >> 2) & 0x03;
            if (ver !== 1 && layer !== 0 && bitrate !== 0 && bitrate !== 15 && sample !== 3) {
                return "mp3";
            }
        }
        return null;
    }

    function validateMediaBytes(filename, declaredMime, data) {
        var bytes = data instanceof Uint8Array ? data : new Uint8Array(data);
        var ext = normalizeExtension(filename || "");
        if (!ext && declaredMime) {
            var m = String(declaredMime).toLowerCase().split(";")[0].trim();
            if (m === "image/png") ext = "png";
            else if (m === "image/jpeg" || m === "image/jpg") ext = "jpg";
            else if (m === "image/webp") ext = "webp";
            else if (m === "image/gif") ext = "gif";
            else if (m === "audio/mpeg" || m === "audio/mp3") ext = "mp3";
            else if (m === "audio/wav" || m === "audio/x-wav" || m === "audio/wave") ext = "wav";
            else if (m === "audio/ogg" || m === "application/ogg") ext = "ogg";
            else if (m === "audio/mp4" || m === "audio/x-m4a" || m === "audio/m4a") ext = "m4a";
        }
        if (ext === "svg" || ext === "svgz" || ext === "html" || ext === "htm" || ext === "xml") {
            return Promise.resolve({ ok: false, error: "unsupported_media_type", message: "出于安全考虑，不支持 SVG/HTML/XML 文件，请转为 PNG/JPG/WebP。" });
        }
        if (!isAllowedExt(ext)) {
            return Promise.resolve({ ok: false, error: "unsupported_media_extension", message: "不支持的文件格式。图片支持 png/jpg/webp/gif，音频支持 mp3/wav/ogg/m4a。" });
        }
        if (bytes.length === 0) {
            return Promise.resolve({ ok: false, error: "empty_media_file", message: "文件为空。" });
        }
        var sniffed = sniffMediaExtension(bytes);
        if (!sniffed || sniffed !== ext) {
            return Promise.resolve({ ok: false, error: "media_magic_mismatch", message: "文件内容与扩展名不匹配（可能已损坏或伪造后缀）。" });
        }
        var limit = maxBytesForExt(ext);
        if (bytes.length > limit) {
            var mb = Math.round(limit / (1024 * 1024));
            return Promise.resolve({
                ok: false,
                error: isImageExt(ext) ? "image_too_large" : "audio_too_large",
                message: isImageExt(ext)
                    ? ("图片超过 " + mb + " MB 上限，建议使用压缩功能缩小尺寸或转为 WebP/JPG。")
                    : ("音频超过 " + mb + " MB 上限，建议截取关键片段或转为 MP3/M4A。")
            });
        }
        return sha256Hex(bytes).then(function (sha) {
            return {
                ok: true,
                filename: sha + "." + ext,
                sha256: sha,
                ext: ext,
                mime_type: mimeForExt(ext),
                size: bytes.length,
                bytes: bytes
            };
        });
    }

    function createEmptyQuestion(type, author) {
        var t = (type === 0 || type === 1 || type === 2) ? type : 0;
        var q = {
            uid: generateUuidV4(),
            type: t,
            level: 1,
            status: "draft",
            content: "",
            answer: "",
            tags: [],
            author: String(author || "").trim(),
            updated_by: String(author || "").trim(),
            notes: "",
            image: "",
            audio: "",
            audio_start: 0,
            audio_end: 0
        };
        if (t === 0) {
            q.options = ["", "", "", ""];
            q.option_images = ["", "", "", ""];
        } else if (t === 2) {
            q.info = ["", "", "", ""];
        }
        return q;
    }

    function validateQuestion(q) {
        if (!q || typeof q !== "object") return { ok: false, error: "question_not_object", message: "题目格式无效。" };
        var t = q.type;
        if (t !== 0 && t !== 1 && t !== 2) return { ok: false, error: "invalid_type", message: "无效题型。" };
        var level = (q.level === undefined || q.level === null) ? 1 : q.level;
        if (typeof level !== "number" || !Number.isInteger(level) || level < 0 || level > 3) {
            return { ok: false, error: "invalid_level", message: "难度等级必须为 0~3。" };
        }
        var status = q.status || "ready";
        if (status !== "ready" && status !== "draft") {
            return { ok: false, error: "invalid_status", message: "状态仅允许 ready 或 draft。" };
        }
        var content = String(q.content || "");
        var answer = String(q.answer || "");
        var image = String(q.image || "");
        var audio = String(q.audio || "");
        if (byteLengthUtf8(content) > LIMITS.CONTENT_MAX_BYTES) return { ok: false, error: "field_too_long_content", message: "题干超出 16 KB 上限。" };
        if (byteLengthUtf8(answer) > LIMITS.TEXT_MAX_BYTES) return { ok: false, error: "field_too_long_answer", message: "答案超出 4 KB 上限。" };
        if (!answer.trim()) return { ok: false, error: "empty_answer", message: "答案不能为空。" };
        if (image && (!isValidMediaFilename(image) || !isImageExt(image))) return { ok: false, error: "invalid_image_filename", message: "题干图片引用无效。" };
        if (audio && (!isValidMediaFilename(audio) || !isAudioExt(audio))) return { ok: false, error: "invalid_audio_filename", message: "题干音频引用无效。" };
        var aStart = Number(q.audio_start || 0);
        var aEnd = Number(q.audio_end || 0);
        if (!isFinite(aStart) || aStart < 0 || aStart > 86400 || !isFinite(aEnd) || aEnd < 0 || aEnd > 86400 || (aEnd > 0 && aEnd <= aStart)) {
            return { ok: false, error: "invalid_audio_clip_range", message: "音频起止时间无效（结束时间须大于开始时间）。" };
        }
        if (!content.trim() && !image && !audio) {
            return { ok: false, error: "empty_content", message: "题干文字、图片、音频至少需提供一项。" };
        }
        if (byteLengthUtf8(String(q.notes || "")) > LIMITS.NOTES_MAX_BYTES) return { ok: false, error: "field_too_long_notes", message: "备注超出 8 KB 上限。" };
        if (byteLengthUtf8(String(q.author || "")) > LIMITS.AUTHOR_MAX_BYTES) return { ok: false, error: "field_too_long_author", message: "署名超出 64 字节上限。" };
        if (byteLengthUtf8(String(q.updated_by || "")) > LIMITS.AUTHOR_MAX_BYTES) return { ok: false, error: "field_too_long_updated_by", message: "修改人超出 64 字节上限。" };
        var tags = Array.isArray(q.tags) ? q.tags : [];
        if (tags.length > LIMITS.TAG_MAX_COUNT) return { ok: false, error: "invalid_tags", message: "标签最多 16 个。" };
        for (var ti = 0; ti < tags.length; ti++) {
            var tv = String(tags[ti] || "").trim();
            if (!tv || byteLengthUtf8(tv) > LIMITS.TAG_MAX_BYTES) return { ok: false, error: "invalid_tags", message: "存在空标签或超过 64 字节的标签。" };
        }
        if (t === 0) {
            var opts = Array.isArray(q.options) ? q.options : [];
            var oimgs = Array.isArray(q.option_images) ? q.option_images : ["", "", "", ""];
            if (opts.length !== 4 || oimgs.length !== 4) return { ok: false, error: "invalid_options", message: "选择题必须包含 4 个选项。" };
            for (var i = 0; i < 4; i++) {
                var ot = String(opts[i] || "");
                var oi = String(oimgs[i] || "");
                if (oi && (!isValidMediaFilename(oi) || !isImageExt(oi))) return { ok: false, error: "invalid_option_image_filename", message: "选项 " + String.fromCharCode(65 + i) + " 图片引用无效。" };
                if (byteLengthUtf8(ot) > LIMITS.TEXT_MAX_BYTES) return { ok: false, error: "invalid_options", message: "选项超出 4 KB 上限。" };
                if (!ot.trim() && !oi) return { ok: false, error: "empty_option", message: "选项 " + String.fromCharCode(65 + i) + " 的文字与图片不能同时为空。" };
            }
        } else if (t === 2) {
            var info = Array.isArray(q.info) ? q.info : [];
            if (info.length !== 4) return { ok: false, error: "invalid_info", message: "信息题必须包含 4 条线索。" };
            for (var ii = 0; ii < 4; ii++) {
                var it = String(info[ii] || "");
                if (!it.trim() || byteLengthUtf8(it) > LIMITS.TEXT_MAX_BYTES) return { ok: false, error: "invalid_info", message: "信息 " + (ii + 1) + " 不能为空或超长。" };
            }
        }
        return { ok: true };
    }

    function normalizeQuestionForManifest(q) {
        var out = {
            uid: String(q.uid || "").trim() || generateUuidV4(),
            type: q.type,
            level: (q.level === undefined || q.level === null) ? 1 : q.level,
            status: q.status === "draft" ? "draft" : "ready",
            content: String(q.content || ""),
            answer: String(q.answer || "")
        };
        if (q.type === 0) {
            out.options = [0, 1, 2, 3].map(function (i) { return String((q.options && q.options[i]) || ""); });
            var oimgs = [0, 1, 2, 3].map(function (i) { return String((q.option_images && q.option_images[i]) || ""); });
            if (oimgs.some(Boolean)) out.option_images = oimgs;
        } else if (q.type === 2) {
            out.info = [0, 1, 2, 3].map(function (i) { return String((q.info && q.info[i]) || ""); });
        }
        if (Array.isArray(q.tags) && q.tags.length > 0) out.tags = q.tags.map(function (t) { return String(t).trim(); }).filter(Boolean);
        if (q.author) out.author = String(q.author).trim();
        if (q.updated_by) out.updated_by = String(q.updated_by).trim();
        if (q.notes) out.notes = String(q.notes);
        if (q.image) out.image = String(q.image);
        if (q.audio) out.audio = String(q.audio);
        if (Number(q.audio_start || 0) > 0) out.audio_start = Number(q.audio_start);
        if (Number(q.audio_end || 0) > 0) out.audio_end = Number(q.audio_end);
        return out;
    }

    function collectReferencedMedia(q) {
        var set = [];
        function add(fn) {
            if (fn && set.indexOf(fn) < 0) set.push(fn);
        }
        add(q.image);
        add(q.audio);
        if (q.type === 0 && Array.isArray(q.option_images)) {
            for (var i = 0; i < 4; i++) add(q.option_images[i]);
        }
        return set;
    }

    // Legacy Responder .txt parser: "<level 1-3> <type 0|1|2>" blocks separated by blank lines
    function parseLegacyTxt(rawText, author) {
        var text = String(rawText || "").replace(/^\uFEFF/, "").replace(/\r\n/g, "\n").replace(/\r/g, "\n");
        var lines = text.split("\n");
        var questions = [];
        var warnings = [];
        var idx = 0;
        while (idx < lines.length) {
            while (idx < lines.length && lines[idx].trim() === "") idx++;
            if (idx >= lines.length) break;
            var header = lines[idx++].trim();
            var m = /^(\d+)\s+(\d+)$/.exec(header);
            if (!m) {
                return { ok: false, error: "第 " + idx + " 行题头格式错误（应为 `<难度> <题型>`）：" + header, questions: [], warnings: warnings };
            }
            var lvl = parseInt(m[1], 10);
            var type = parseInt(m[2], 10);
            if (lvl < 1 || lvl > 3) {
                warnings.push("第 " + idx + " 行难度 " + lvl + " 超出 1-3，已重置为 1。");
                lvl = 1;
            }
            if (type !== 0 && type !== 1 && type !== 2) {
                return { ok: false, error: "第 " + idx + " 行题型无效（仅支持 0/1/2）：" + type, questions: [], warnings: warnings };
            }
            var need = (type === 0) ? 6 : (type === 1 ? 2 : 6);
            if (idx + need > lines.length) {
                return { ok: false, error: "第 " + idx + " 行附近题目内容不完整（预期 " + need + " 行）。", questions: [], warnings: warnings };
            }
            var q = createEmptyQuestion(type, author);
            q.level = lvl;
            q.status = "ready";
            q.content = lines[idx++].trim();
            if (type === 0) {
                q.options = [lines[idx++].trim(), lines[idx++].trim(), lines[idx++].trim(), lines[idx++].trim()];
                q.option_images = ["", "", "", ""];
                var ans = lines[idx++].trim().toUpperCase();
                if (!/^[A-D]$/.test(ans)) {
                    return { ok: false, error: "选择题答案必须为 A-D，实际为：" + ans, questions: [], warnings: warnings };
                }
                q.answer = ans;
            } else if (type === 1) {
                q.answer = lines[idx++].trim();
            } else {
                q.info = [lines[idx++].trim(), lines[idx++].trim(), lines[idx++].trim(), lines[idx++].trim()];
                q.answer = lines[idx++].trim();
            }
            var v = validateQuestion(q);
            if (!v.ok) {
                return { ok: false, error: "解析第 " + (questions.length + 1) + " 题失败：" + v.message, questions: [], warnings: warnings };
            }
            questions.push(q);
        }
        return { ok: true, questions: questions, warnings: warnings };
    }

    function normalizeTextForDup(s) {
        var norm = String(s || "");
        if (typeof norm.normalize === "function") norm = norm.normalize("NFKC");
        return norm.toLowerCase().replace(/[\s\u3000.,!?;:'"`~()\[\]{}<>\/\\|@#$%^&*_+=\-—，。！？；：、“”‘’（）【】《》]/g, "");
    }

    function trigramSet(normStr) {
        var set = {};
        if (normStr.length < 3) return set;
        for (var i = 0; i <= normStr.length - 3; i++) {
            set[normStr.slice(i, i + 3)] = true;
        }
        return set;
    }

    function jaccard(a, b) {
        var keysA = Object.keys(a);
        var keysB = Object.keys(b);
        if (!keysA.length || !keysB.length) return 0;
        var inter = 0;
        for (var i = 0; i < keysA.length; i++) {
            if (b[keysA[i]]) inter++;
        }
        var union = keysA.length + keysB.length - inter;
        return union > 0 ? inter / union : 0;
    }

    function mediaSignature(q) {
        var parts = [q.image || "", q.audio || "", String(q.audio_start || 0), String(q.audio_end || 0)];
        if (q.type === 0 && Array.isArray(q.option_images)) parts = parts.concat(q.option_images);
        return parts.join("|");
    }

    function findDuplicatePairs(questions) {
        var feats = questions.map(function (q) {
            var norm = normalizeTextForDup(q.content);
            return { q: q, norm: norm, grams: trigramSet(norm), msig: mediaSignature(q) };
        });
        var pairs = [];
        for (var i = 0; i < feats.length; i++) {
            for (var j = 0; j < i; j++) {
                var a = feats[j], b = feats[i];
                if (a.q.type !== b.q.type) continue;
                // Distinct media means distinct question even if stem text is identical ("请识别下图")
                if (a.msig !== b.msig) continue;
                if (a.norm && b.norm && a.norm === b.norm) {
                    pairs.push({ a: a.q.uid, b: b.q.uid, reason: "same_stem", similarity: 1.0 });
                } else if (!a.norm && !b.norm && a.msig && a.msig === b.msig && a.q.answer === b.q.answer) {
                    pairs.push({ a: a.q.uid, b: b.q.uid, reason: "same_media_answer", similarity: 1.0 });
                } else if (a.norm.length >= 4 && b.norm.length >= 4) {
                    var sim = jaccard(a.grams, b.grams);
                    if (sim >= 0.8) {
                        pairs.push({ a: a.q.uid, b: b.q.uid, reason: "similar_stem", similarity: Math.round(sim * 1000) / 1000 });
                    }
                }
            }
        }
        return pairs;
    }

    function isSafeZipEntryName(name) {
        if (!name || name.length > 256) return false;
        if (name[0] === "/" || name[0] === "\\" || name.indexOf("\\") >= 0 || name.indexOf(":") >= 0 || name.indexOf("\0") >= 0) return false;
        var segs = name.split("/");
        for (var i = 0; i < segs.length; i++) {
            if (segs[i] === ".." || segs[i] === ".") return false;
        }
        return true;
    }

    function exportPackageZip(questions, mediaBytesMap, opts, fflateLib) {
        var fflate = fflateLib || global.fflate;
        if (!fflate || typeof fflate.zipSync !== "function") {
            return Promise.resolve({ ok: false, error: "fflate_missing", message: "ZIP 压缩库未加载。" });
        }
        opts = opts || {};
        var normQs = [];
        var mediaList = [];
        var mediaSeen = {};
        var errors = [];

        for (var i = 0; i < questions.length; i++) {
            var v = validateQuestion(questions[i]);
            if (!v.ok) {
                errors.push("第 " + (i + 1) + " 题：" + v.message);
                continue;
            }
            var mq = normalizeQuestionForManifest(questions[i]);
            normQs.push(mq);
            var refs = collectReferencedMedia(mq);
            for (var r = 0; r < refs.length; r++) {
                var fn = refs[r];
                if (!mediaSeen[fn]) {
                    var bytes = mediaBytesMap && mediaBytesMap[fn];
                    if (!bytes || !bytes.length) {
                        errors.push("缺失媒体文件：" + fn);
                        continue;
                    }
                    mediaSeen[fn] = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
                    var ext = normalizeExtension(fn);
                    mediaList.push({
                        filename: fn,
                        sha256: fn.slice(0, 64),
                        size: mediaSeen[fn].length,
                        ext: ext,
                        mime_type: mimeForExt(ext)
                    });
                }
            }
        }
        if (errors.length > 0) {
            return Promise.resolve({ ok: false, error: "validation_failed", message: errors.join("\n"), errors: errors });
        }

        var manifest = {
            schema_version: SCHEMA_VERSION,
            exported_at: new Date().toISOString().replace(/\.\d{3}Z$/, "Z"),
            media: mediaList,
            questions: normQs
        };
        if (opts.exporter) manifest.exporter = String(opts.exporter).trim();
        if (opts.notes) manifest.notes = String(opts.notes);

        var files = {};
        files["manifest.json"] = [utf8Bytes(JSON.stringify(manifest, null, 2)), { level: 6 }];
        for (var m = 0; m < mediaList.length; m++) {
            var mf = mediaList[m];
            var lvl = mf.ext === "wav" ? 6 : 0;
            files["media/" + mf.filename] = [mediaSeen[mf.filename], { level: lvl }];
        }
        var zipped = fflate.zipSync(files);
        return sha256Hex(zipped).then(function (sha) {
            return {
                ok: true,
                zipBytes: zipped,
                manifest: manifest,
                sha256: sha,
                questionCount: normQs.length,
                mediaCount: mediaList.length
            };
        });
    }

    function importPackageZip(zipData, fflateLib) {
        var fflate = fflateLib || global.fflate;
        if (!fflate || typeof fflate.unzipSync !== "function") {
            return Promise.resolve({ ok: false, error: "fflate_missing", message: "ZIP 解压库未加载。" });
        }
        var raw = zipData instanceof Uint8Array ? zipData : new Uint8Array(zipData);
        if (raw.length === 0) return Promise.resolve({ ok: false, error: "empty_package", message: "ZIP 文件为空。" });
        if (raw.length > LIMITS.PACKAGE_MAX_BYTES) return Promise.resolve({ ok: false, error: "package_too_large", message: "ZIP 超过 1 GB 上限。" });

        var entries;
        var entryCount = 0;
        var declaredTotal = 0;
        var seenEntries = Object.create(null);
        var seenMediaCanonical = Object.create(null);
        var MAX_ENTRIES = 50000;
        var MAX_TOTAL_BYTES = 2 * 1024 * 1024 * 1024;
        try {
            entries = fflate.unzipSync(raw, {
                filter: function (file) {
                    entryCount++;
                    if (entryCount > MAX_ENTRIES) {
                        throw new Error("zip_too_many_entries");
                    }
                    if (!isSafeZipEntryName(file.name)) {
                        throw new Error("zip_slip_detected:" + file.name);
                    }
                    if (seenEntries[file.name]) {
                        throw new Error("zip_duplicate_entry:" + file.name);
                    }
                    seenEntries[file.name] = true;
                    if (file.name !== "manifest.json" && file.name !== "media/" && file.name.indexOf("media/") !== 0) {
                        throw new Error("unexpected_entry:" + file.name);
                    }
                    var origSize = Number(file.originalSize || 0);
                    if (!isFinite(origSize) || origSize < 0) {
                        throw new Error("invalid_entry_size:" + file.name);
                    }
                    if (file.name === "manifest.json" && origSize > 32 * 1024 * 1024) {
                        throw new Error("manifest_too_large");
                    }
                    if (file.name.indexOf("media/") === 0 && file.name !== "media/") {
                        var mname = file.name.slice(6);
                        if (!isValidMediaFilename(mname) || mname.indexOf("/") >= 0) {
                            throw new Error("invalid_media_filename:" + file.name);
                        }
                        var mext = normalizeExtension(mname);
                        var canonM = mname.slice(0, 64) + "." + mext;
                        if (seenMediaCanonical[canonM]) {
                            throw new Error("zip_duplicate_entry:" + file.name);
                        }
                        seenMediaCanonical[canonM] = true;
                        if (origSize > maxBytesForExt(mext)) {
                            throw new Error(isImageExt(mext) ? "image_too_large" : "audio_too_large");
                        }
                    }
                    declaredTotal += origSize;
                    if (declaredTotal > MAX_TOTAL_BYTES) {
                        throw new Error("zip_bomb_total_too_large");
                    }
                    return true;
                }
            });
        } catch (err) {
            return Promise.resolve({ ok: false, error: String(err && err.message || err), message: "题库包安全校验失败：" + String(err && err.message || err) });
        }

        if (!entries["manifest.json"]) {
            return Promise.resolve({ ok: false, error: "missing_manifest", message: "缺少 manifest.json。" });
        }
        var manifest;
        try {
            manifest = JSON.parse(utf8Decode(entries["manifest.json"]));
        } catch (err) {
            return Promise.resolve({ ok: false, error: "invalid_manifest_json", message: "manifest.json 解析失败。" });
        }
        if (!manifest || manifest.schema_version !== SCHEMA_VERSION || !Array.isArray(manifest.questions)) {
            return Promise.resolve({ ok: false, error: "unsupported_schema_version", message: "仅支持 schema_version = 1 的 Responder 题库包。" });
        }

        var mediaKeys = Object.keys(entries).filter(function (k) { return k.indexOf("media/") === 0 && k !== "media/"; });
        var mediaMap = {};
        var badMedia = [];
        var checks = mediaKeys.map(function (k) {
            var fn = k.slice(6);
            if (!isValidMediaFilename(fn) || fn.indexOf("/") >= 0) {
                badMedia.push({ entry: k, error: "invalid_media_filename" });
                return Promise.resolve();
            }
            var data = entries[k];
            var ext = normalizeExtension(fn);
            var sniffed = sniffMediaExtension(data);
            if (!sniffed || sniffed !== ext) {
                badMedia.push({ entry: k, error: "media_magic_mismatch" });
                return Promise.resolve();
            }
            if (data.length > maxBytesForExt(ext)) {
                badMedia.push({ entry: k, error: isImageExt(ext) ? "image_too_large" : "audio_too_large" });
                return Promise.resolve();
            }
            return sha256Hex(data).then(function (sha) {
                if (sha !== fn.slice(0, 64)) {
                    badMedia.push({ entry: k, error: "media_sha256_mismatch" });
                    return;
                }
                mediaMap[sha + "." + ext] = data;
            });
        });

        return Promise.all(checks).then(function () {
            var questions = [];
            var invalidQuestions = [];
            var missingMedia = [];
            var referenced = {};
            var seenUid = {};
            var duplicateUids = [];

            for (var i = 0; i < manifest.questions.length; i++) {
                var q = manifest.questions[i];
                var v = validateQuestion(q);
                if (!v.ok) {
                    invalidQuestions.push({ index: i, uid: q && q.uid || "", error: v.error, message: v.message });
                    continue;
                }
                var norm = normalizeQuestionForManifest(q);
                var normFn = function (fn) {
                    return (fn && isValidMediaFilename(fn)) ? (fn.slice(0, 64) + "." + normalizeExtension(fn)) : fn;
                };
                if (norm.image) norm.image = normFn(norm.image);
                if (norm.audio) norm.audio = normFn(norm.audio);
                if (Array.isArray(norm.option_images)) norm.option_images = norm.option_images.map(normFn);
                if (seenUid[norm.uid]) duplicateUids.push(norm.uid);
                seenUid[norm.uid] = true;
                var refs = collectReferencedMedia(norm);
                for (var r = 0; r < refs.length; r++) {
                    referenced[refs[r]] = true;
                    if (!mediaMap[refs[r]] && missingMedia.indexOf(refs[r]) < 0) missingMedia.push(refs[r]);
                }
                questions.push(norm);
            }

            var unreferenced = Object.keys(mediaMap).filter(function (fn) { return !referenced[fn]; });
            var ok = badMedia.length === 0 && invalidQuestions.length === 0 && missingMedia.length === 0 && duplicateUids.length === 0;
            return {
                ok: ok,
                manifest: manifest,
                questions: questions,
                mediaMap: mediaMap,
                badMedia: badMedia,
                invalidQuestions: invalidQuestions,
                missingMedia: missingMedia,
                unreferencedMedia: unreferenced,
                duplicateUids: duplicateUids
            };
        });
    }

    var api = {
        SCHEMA_VERSION: SCHEMA_VERSION,
        LIMITS: LIMITS,
        sha256HexSync: sha256HexSync,
        sha256Hex: sha256Hex,
        generateUuidV4: generateUuidV4,
        normalizeExtension: normalizeExtension,
        isImageExt: isImageExt,
        isAudioExt: isAudioExt,
        isAllowedExt: isAllowedExt,
        isValidMediaFilename: isValidMediaFilename,
        mimeForExt: mimeForExt,
        maxBytesForExt: maxBytesForExt,
        sniffMediaExtension: sniffMediaExtension,
        validateMediaBytes: validateMediaBytes,
        createEmptyQuestion: createEmptyQuestion,
        validateQuestion: validateQuestion,
        normalizeQuestionForManifest: normalizeQuestionForManifest,
        collectReferencedMedia: collectReferencedMedia,
        parseLegacyTxt: parseLegacyTxt,
        findDuplicatePairs: findDuplicatePairs,
        isSafeZipEntryName: isSafeZipEntryName,
        exportPackageZip: exportPackageZip,
        importPackageZip: importPackageZip,
        SHA256_RE: SHA256_RE
    };

    var root = global.ResponderEditor = global.ResponderEditor || {};
    root.core = api;
    if (typeof module !== "undefined" && module.exports) {
        module.exports = api;
    }
})(typeof window !== "undefined" ? window : globalThis);
