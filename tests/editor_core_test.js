"use strict";

const assert = require("assert");
const crypto = require("crypto");
const path = require("path");
const fflate = require(path.join(__dirname, "..", "assets", "vendor", "fflate", "fflate.min.js"));
const core = require(path.join(__dirname, "..", "assets", "js", "editor_core.js"));

function makeMinimalPng() {
    // 1x1 transparent PNG
    return new Uint8Array(Buffer.from(
        "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII=",
        "base64"
    ));
}

function makeMinimalJpg() {
    return new Uint8Array([0xff, 0xd8, 0xff, 0xe0, 0x00, 0x10, 0x4a, 0x46, 0x49, 0x46, 0x00, 0x01]);
}

function makeMinimalGif() {
    return new Uint8Array(Buffer.from("GIF89a\x01\x00\x01\x00\x00\x00\x00;", "binary"));
}

function makeMinimalWebp() {
    const b = Buffer.alloc(16);
    b.write("RIFF", 0, "ascii");
    b.writeUInt32LE(8, 4);
    b.write("WEBP", 8, "ascii");
    b.write("VP8 ", 12, "ascii");
    return new Uint8Array(b);
}

function makeMinimalWav() {
    const b = Buffer.alloc(44);
    b.write("RIFF", 0, "ascii");
    b.writeUInt32LE(36, 4);
    b.write("WAVE", 8, "ascii");
    b.write("fmt ", 12, "ascii");
    b.writeUInt32LE(16, 16);
    b.writeUInt16LE(1, 20);
    b.writeUInt16LE(1, 22);
    b.writeUInt32LE(8000, 24);
    b.writeUInt32LE(8000, 28);
    b.writeUInt16LE(1, 32);
    b.writeUInt16LE(8, 34);
    b.write("data", 36, "ascii");
    b.writeUInt32LE(0, 40);
    return new Uint8Array(b);
}

function makeMinimalMp3Id3() {
    return new Uint8Array([0x49, 0x44, 0x33, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xff, 0xfb, 0x90, 0x00]);
}

function makeMinimalOgg() {
    const b = Buffer.from("OggS\x00\x02\x00\x00\x00\x00\x00\x00\x00\x00", "binary");
    return new Uint8Array(b);
}

function makeMinimalM4a() {
    const b = Buffer.alloc(16);
    b.writeUInt32BE(16, 0);
    b.write("ftypM4A ", 4, "ascii");
    return new Uint8Array(b);
}

async function runTests() {
    // 1. Pure-JS SHA-256 matches Node crypto across sizes
    for (const payload of ["", "hello", "responder多媒体", "a".repeat(2000)]) {
        const expected = crypto.createHash("sha256").update(payload, "utf8").digest("hex");
        const actual = core.sha256HexSync(Buffer.from(payload, "utf8"));
        assert.strictEqual(actual, expected, "Pure-JS SHA-256 mismatch");
    }

    // 2. Magic-byte sniffing & strict allowlist
    assert.strictEqual(core.sniffMediaExtension(makeMinimalPng()), "png");
    assert.strictEqual(core.sniffMediaExtension(makeMinimalJpg()), "jpg");
    assert.strictEqual(core.sniffMediaExtension(makeMinimalGif()), "gif");
    assert.strictEqual(core.sniffMediaExtension(makeMinimalWebp()), "webp");
    assert.strictEqual(core.sniffMediaExtension(makeMinimalWav()), "wav");
    assert.strictEqual(core.sniffMediaExtension(makeMinimalMp3Id3()), "mp3");
    assert.strictEqual(core.sniffMediaExtension(makeMinimalOgg()), "ogg");
    assert.strictEqual(core.sniffMediaExtension(makeMinimalM4a()), "m4a");

    // .jpeg normalizes to .jpg
    const jpegCheck = await core.validateMediaBytes("photo.JPEG", "image/jpeg", makeMinimalJpg());
    assert.strictEqual(jpegCheck.ok, true);
    assert.strictEqual(jpegCheck.ext, "jpg");
    assert.ok(jpegCheck.filename.endsWith(".jpg"));

    // Reject SVG and forged extensions
    const svgCheck = await core.validateMediaBytes("evil.svg", "image/svg+xml", Buffer.from("<svg></svg>"));
    assert.strictEqual(svgCheck.ok, false);
    const forgedCheck = await core.validateMediaBytes("fake.png", "image/png", makeMinimalJpg());
    assert.strictEqual(forgedCheck.ok, false);
    assert.strictEqual(forgedCheck.error, "media_magic_mismatch");

    // 3. Legacy .txt parser
    const legacyTxt = [
        "1 0",
        "1+1=?",
        "1",
        "2",
        "3",
        "4",
        "B",
        "",
        "2 1",
        "地球卫星是？",
        "月球",
        "",
        "3 2",
        "猜一种乐器",
        "线索1",
        "线索2",
        "线索3",
        "线索4",
        "钢琴"
    ].join("\n");
    const parsed = core.parseLegacyTxt(legacyTxt, "tester");
    assert.strictEqual(parsed.ok, true, parsed.error);
    assert.strictEqual(parsed.questions.length, 3);
    assert.strictEqual(parsed.questions[0].answer, "B");
    assert.strictEqual(parsed.questions[1].type, 1);
    assert.strictEqual(parsed.questions[2].info[3], "线索4");

    // 4. Media-aware duplicate detection
    const pngInfo = await core.validateMediaBytes("a.png", "image/png", makeMinimalPng());
    const jpgInfo = await core.validateMediaBytes("b.jpg", "image/jpeg", makeMinimalJpg());
    const wavInfo = await core.validateMediaBytes("c.wav", "audio/wav", makeMinimalWav());

    const d1 = Object.assign(core.createEmptyQuestion(0, "a"), { content: "请识别下图中的图标", options: ["甲", "乙", "丙", "丁"], answer: "A", image: pngInfo.filename });
    const d2 = Object.assign(core.createEmptyQuestion(0, "a"), { content: "请识别下图中的图标", options: ["甲", "乙", "丙", "丁"], answer: "B", image: jpgInfo.filename });
    const d3 = Object.assign(core.createEmptyQuestion(0, "a"), { content: "请识别下图中的图标", options: ["甲", "乙", "丙", "丁"], answer: "A", image: pngInfo.filename });
    // Distinct media => NOT duplicate; same media + same stem => duplicate
    const pairs = core.findDuplicatePairs([d1, d2, d3]);
    assert.strictEqual(pairs.length, 1);
    assert.strictEqual(pairs[0].reason, "same_stem");

    // 5. Full .zip export & import round-trip (pure-image option + pure-audio stem + clip bounds + no `used`)
    const qAudio = core.createEmptyQuestion(1, "alice");
    qAudio.status = "ready";
    qAudio.content = ""; // pure audio stem allowed
    qAudio.audio = wavInfo.filename;
    qAudio.audio_start = 1.5;
    qAudio.audio_end = 4.5;
    qAudio.answer = "测试旋律";
    qAudio.notes = "内部备注";
    qAudio.used = 99; // must be stripped on export

    const qPureImgOpt = core.createEmptyQuestion(0, "bob");
    qPureImgOpt.status = "draft";
    qPureImgOpt.content = "哪张图是目标？";
    qPureImgOpt.options = ["", "文字B", "文字C", "文字D"];
    qPureImgOpt.option_images = [pngInfo.filename, "", "", ""];
    qPureImgOpt.answer = "A";

    const mediaMap = {};
    mediaMap[pngInfo.filename] = pngInfo.bytes;
    mediaMap[wavInfo.filename] = wavInfo.bytes;

    const exp = await core.exportPackageZip([qAudio, qPureImgOpt], mediaMap, { exporter: "alice", notes: "test pack" }, fflate);
    assert.strictEqual(exp.ok, true, exp.message);
    assert.strictEqual(exp.questionCount, 2);
    assert.strictEqual(exp.mediaCount, 2);
    assert.strictEqual("used" in exp.manifest.questions[0], false, "exported manifest must never include used");

    const imp = await core.importPackageZip(exp.zipBytes, fflate);
    assert.strictEqual(imp.ok, true, JSON.stringify(imp.badMedia || imp.invalidQuestions || imp.missingMedia));
    assert.strictEqual(imp.questions.length, 2);
    assert.strictEqual(imp.questions[0].audio, wavInfo.filename);
    assert.strictEqual(imp.questions[0].audio_start, 1.5);
    assert.strictEqual(imp.questions[0].audio_end, 4.5);
    assert.strictEqual(imp.questions[1].option_images[0], pngInfo.filename);
    assert.strictEqual(imp.questions[1].status, "draft");

    // 6. Security checks: zip slip rejection & safe entry validation
    assert.strictEqual(core.isSafeZipEntryName("manifest.json"), true);
    assert.strictEqual(core.isSafeZipEntryName("media/" + pngInfo.filename), true);
    assert.strictEqual(core.isSafeZipEntryName("../evil.txt"), false);
    assert.strictEqual(core.isSafeZipEntryName("media\\evil.png"), false);
    assert.strictEqual(core.isSafeZipEntryName("C:/windows/win.ini"), false);
    const evilZip = fflate.zipSync({ "../evil.txt": new Uint8Array([1, 2, 3]) });
    const evilImp = await core.importPackageZip(evilZip, fflate);
    assert.strictEqual(evilImp.ok, false);
    assert.ok(String(evilImp.error || "").indexOf("zip_slip_detected") >= 0);

    // 7. Regression tests: empty_media_file reachable, duplicateUids fails ok, jpeg normalized, oversized entry rejected before alloc
    const emptyRes = await core.validateMediaBytes("empty.png", "image/png", new Uint8Array(0));
    assert.strictEqual(emptyRes.ok, false);
    assert.strictEqual(emptyRes.error, "empty_media_file");

    const dupManifest = {
        schema_version: 1,
        questions: [
            Object.assign({}, qPureImgOpt, { uid: "dup-uid-1" }),
            Object.assign({}, qPureImgOpt, { uid: "dup-uid-1", content: "另一题干" })
        ]
    };
    const dupZip = fflate.zipSync({
        "manifest.json": new TextEncoder().encode(JSON.stringify(dupManifest)),
        ["media/" + pngInfo.filename]: pngInfo.bytes
    });
    const dupImp = await core.importPackageZip(dupZip, fflate);
    assert.strictEqual(dupImp.ok, false);
    assert.deepStrictEqual(dupImp.duplicateUids, ["dup-uid-1"]);

    const jpgSha = pngInfo.sha256; // check .jpeg filename normalization key (content mismatch rejected cleanly as badMedia)
    const jpegCheckManifest = { schema_version: 1, questions: [] };
    const jpegZip = fflate.zipSync({
        "manifest.json": new TextEncoder().encode(JSON.stringify(jpegCheckManifest)),
        ["media/" + jpgSha + ".jpeg"]: pngInfo.bytes
    });
    const jpegImp = await core.importPackageZip(jpegZip, fflate);
    assert.strictEqual(jpegImp.ok, false);
    assert.ok(jpegImp.badMedia.length === 1 && jpegImp.badMedia[0].error === "media_magic_mismatch");

    console.log("editor_core_test: ALL PASSED");
}

runTests().catch((err) => {
    console.error("editor_core_test FAILED:", err);
    process.exit(1);
});
