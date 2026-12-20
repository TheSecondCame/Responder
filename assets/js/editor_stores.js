// editor_stores.js : 解耦存储适配层（ZipStore 离线 IndexedDB + ServerApiStore Responder 服务端）

(function (global) {
    "use strict";

    var DB_NAME = "responder_offline_editor_v1";
    var DB_VERSION = 1;

    function openIndexedDb() {
        return new Promise(function (resolve, reject) {
            if (!global.indexedDB) {
                reject(new Error("当前浏览器不支持 IndexedDB"));
                return;
            }
            var req = global.indexedDB.open(DB_NAME, DB_VERSION);
            req.onupgradeneeded = function (ev) {
                var db = ev.target.result;
                if (!db.objectStoreNames.contains("questions")) {
                    db.createObjectStore("questions", { keyPath: "uid" });
                }
                if (!db.objectStoreNames.contains("media")) {
                    db.createObjectStore("media", { keyPath: "filename" });
                }
                if (!db.objectStoreNames.contains("meta")) {
                    db.createObjectStore("meta", { keyPath: "key" });
                }
            };
            req.onsuccess = function () { resolve(req.result); };
            req.onerror = function () { reject(req.error || new Error("打开 IndexedDB 失败")); };
        });
    }

    function txReq(req) {
        return new Promise(function (resolve, reject) {
            req.onsuccess = function () { resolve(req.result); };
            req.onerror = function () { reject(req.error || new Error("IndexedDB 操作失败")); };
        });
    }

    function createZipStore(core) {
        core = core || global.ResponderEditor.core;
        var memQuestions = new Map();
        var memMedia = new Map();
        var isMemFallback = false;
        var dbPromise = openIndexedDb().catch(function () {
            isMemFallback = true;
            return null;
        });
        var dirty = false;

        function waitTx(tx, resultVal) {
            return new Promise(function (resolve, reject) {
                tx.oncomplete = function () { resolve(resultVal); };
                tx.onerror = function () { reject(tx.error || new Error("IndexedDB 事务失败")); };
                tx.onabort = function () { reject(tx.error || new Error("IndexedDB 事务已中止")); };
            });
        }

        function getAllQuestions() {
            return dbPromise.then(function (db) {
                if (!db) return Array.from(memQuestions.values());
                var tx = db.transaction("questions", "readonly");
                return txReq(tx.objectStore("questions").getAll());
            });
        }

        function putQuestion(q) {
            var norm = core.normalizeQuestionForManifest(q);
            return dbPromise.then(function (db) {
                if (!db) {
                    memQuestions.set(norm.uid, norm);
                    dirty = true;
                    return norm;
                }
                var tx = db.transaction(["questions", "meta"], "readwrite");
                tx.objectStore("questions").put(norm);
                tx.objectStore("meta").put({ key: "dirty", value: true });
                return waitTx(tx, norm).then(function (res) {
                    dirty = true;
                    return res;
                });
            });
        }

        function deleteQuestion(uid) {
            return dbPromise.then(function (db) {
                if (!db) {
                    memQuestions.delete(uid);
                    dirty = true;
                    return true;
                }
                var tx = db.transaction(["questions", "meta"], "readwrite");
                tx.objectStore("questions").delete(uid);
                tx.objectStore("meta").put({ key: "dirty", value: true });
                return waitTx(tx, true).then(function (res) {
                    dirty = true;
                    return res;
                });
            });
        }

        function clearAll() {
            return dbPromise.then(function (db) {
                if (!db) {
                    memQuestions.clear();
                    memMedia.clear();
                    dirty = false;
                    return true;
                }
                var tx = db.transaction(["questions", "media", "meta"], "readwrite");
                tx.objectStore("questions").clear();
                tx.objectStore("media").clear();
                tx.objectStore("meta").put({ key: "dirty", value: false });
                return waitTx(tx, true).then(function (res) {
                    dirty = false;
                    return res;
                });
            });
        }

        function saveMedia(filename, declaredMime, bytes) {
            return core.validateMediaBytes(filename, declaredMime, bytes).then(function (res) {
                if (!res.ok) return res;
                var blob = new Blob([res.bytes], { type: res.mime_type });
                var outMeta = { ok: true, filename: res.filename, sha256: res.sha256, ext: res.ext, mime_type: res.mime_type, size: res.size };
                return dbPromise.then(function (db) {
                    if (!db) {
                        memMedia.set(res.filename, res.bytes);
                        dirty = true;
                        return outMeta;
                    }
                    var tx = db.transaction(["media", "meta"], "readwrite");
                    tx.objectStore("media").put({ filename: res.filename, mime_type: res.mime_type, size: res.size, blob: blob });
                    tx.objectStore("meta").put({ key: "dirty", value: true });
                    return waitTx(tx, outMeta).then(function (r) {
                        dirty = true;
                        return r;
                    });
                });
            });
        }

        function getMediaBytes(filename) {
            return dbPromise.then(function (db) {
                if (!db) return memMedia.get(filename) || null;
                var tx = db.transaction("media", "readonly");
                return txReq(tx.objectStore("media").get(filename)).then(function (row) {
                    if (!row || !row.blob) return null;
                    return row.blob.arrayBuffer().then(function (ab) { return new Uint8Array(ab); });
                });
            });
        }

        function getMediaUrl(filename) {
            return dbPromise.then(function (db) {
                if (!db) {
                    var bytes = memMedia.get(filename);
                    if (!bytes) return "";
                    return URL.createObjectURL(new Blob([bytes], { type: core.mimeForExt(filename) }));
                }
                var tx = db.transaction("media", "readonly");
                return txReq(tx.objectStore("media").get(filename)).then(function (row) {
                    if (!row || !row.blob) return "";
                    return URL.createObjectURL(row.blob);
                });
            });
        }

        function isDirty() {
            return dbPromise.then(function (db) {
                if (!db) return dirty;
                var tx = db.transaction("meta", "readonly");
                return txReq(tx.objectStore("meta").get("dirty")).then(function (row) {
                    return row ? !!row.value : dirty;
                });
            });
        }

        function markClean() {
            return dbPromise.then(function (db) {
                if (!db) {
                    dirty = false;
                    return true;
                }
                var tx = db.transaction("meta", "readwrite");
                tx.objectStore("meta").put({ key: "dirty", value: false });
                return waitTx(tx, true).then(function (res) {
                    dirty = false;
                    return res;
                });
            });
        }

        function exportZip(filteredQuestions, opts) {
            var refs = {};
            filteredQuestions.forEach(function (q) {
                core.collectReferencedMedia(q).forEach(function (fn) { refs[fn] = true; });
            });
            var fns = Object.keys(refs);
            var map = {};
            return Promise.all(fns.map(function (fn) {
                return getMediaBytes(fn).then(function (bytes) {
                    if (bytes) map[fn] = bytes;
                });
            })).then(function () {
                return core.exportPackageZip(filteredQuestions, map, opts, global.fflate);
            }).then(function (res) {
                if (res.ok && opts && opts.markClean !== false) {
                    return markClean().then(function () { return res; });
                }
                return res;
            });
        }

        return {
            mode: "offline",
            list: function (filters) {
                return getAllQuestions().then(function (items) {
                    filters = filters || {};
                    var q = String(filters.q || "").trim().toLowerCase();
                    var filtered = items.filter(function (it) {
                        if (filters.type !== undefined && filters.type !== "" && Number(filters.type) !== it.type) return false;
                        if (filters.level !== undefined && filters.level !== "" && Number(filters.level) !== it.level) return false;
                        if (filters.status && (it.status || "ready") !== filters.status) return false;
                        var hasM = core.collectReferencedMedia(it).length > 0;
                        if (filters.has_media === "1" && !hasM) return false;
                        if (filters.has_media === "0" && hasM) return false;
                        if (filters.tag && (!Array.isArray(it.tags) || it.tags.indexOf(filters.tag) < 0)) return false;
                        if (filters.author) {
                            var a = String(filters.author).toLowerCase();
                            if (String(it.author || "").toLowerCase().indexOf(a) < 0 && String(it.updated_by || "").toLowerCase().indexOf(a) < 0) return false;
                        }
                        if (q) {
                            var hay = [it.uid, it.content, it.answer, it.author, it.updated_by, it.notes]
                                .concat(it.options || [], it.info || [], it.tags || []).join(" ").toLowerCase();
                            if (hay.indexOf(q) < 0) return false;
                        }
                        return true;
                    });
                    return { items: filtered, total: filtered.length, allItems: items };
                });
            },
            saveQuestion: putQuestion,
            deleteQuestion: deleteQuestion,
            saveMedia: saveMedia,
            getMediaBytes: getMediaBytes,
            getMediaUrl: getMediaUrl,
            clearAll: clearAll,
            exportZip: exportZip,
            isDirty: isDirty,
            markClean: markClean,
            isMemoryFallback: function () {
                return dbPromise.then(function () { return isMemFallback; });
            }
        };
    }

    // Responder Server API adapter (mounted by #59 on /main/problems)
    function createServerApiStore(core, baseUrl) {
        core = core || global.ResponderEditor.core;
        var base = String(baseUrl || "").replace(/\/+$/, "");

        var authRedirected = false;
        function handleAuthError(status, errCode) {
            if (status === 401 && !authRedirected) {
                authRedirected = true;
                try {
                    if (global.location) global.location.href = "/start";
                } catch (e) {}
            } else if (status === 403 && errCode === "csrf_forbidden") {
                return "跨站请求被拒绝（403），请刷新页面后重试";
            }
            return "";
        }

        function parseJsonResp(resp) {
            return resp.text().then(function (txt) {
                var parsed = null;
                try { parsed = txt ? JSON.parse(txt) : null; } catch (e) { parsed = null; }
                if (!parsed || typeof parsed !== "object") {
                    parsed = { ok: false, error: "HTTP " + resp.status };
                }
                var authMsg = handleAuthError(resp.status, parsed.error);
                if (resp.status === 401 && !parsed.error) parsed.error = "unauthorized";
                if (authMsg) parsed.message = authMsg;
                return { status: resp.status, json: parsed };
            });
        }

        function uploadMedia(filename, declaredMime, bytes) {
            return core.validateMediaBytes(filename, declaredMime, bytes).then(function (v) {
                if (!v.ok) return v;
                // <= 4 MB direct multipart; > 4 MB chunked upload (keeps global 8 MB limit intact)
                if (v.size <= core.LIMITS.CHUNK_BYTES) {
                    var fd = new FormData();
                    fd.append("file", new Blob([v.bytes], { type: v.mime_type }), v.filename);
                    fd.append("sha256", v.sha256);
                    return fetch(base + "/main/problems/media/upload", { method: "POST", body: fd, credentials: "same-origin" })
                        .then(parseJsonResp)
                        .then(function (r) {
                            if (!r.json || !r.json.ok) return { ok: false, status: r.status, error: (r.json && r.json.error) || "upload_failed", message: "上传失败：" + ((r.json && r.json.error) || r.status) };
                            return Object.assign({ ok: true }, r.json.data);
                        });
                }
                var uploadId = "";
                return fetch(base + "/main/problems/media/upload/init", {
                    method: "POST",
                    headers: { "Content-Type": "application/json" },
                    credentials: "same-origin",
                    body: JSON.stringify({ filename: v.filename, mime_type: v.mime_type, size: v.size, sha256: v.sha256 })
                }).then(parseJsonResp).then(function (initR) {
                    if (!initR.json || !initR.json.ok) throw new Error((initR.json && initR.json.error) || "init_failed");
                    uploadId = initR.json.data.upload_id;
                    var chunkSize = initR.json.data.chunk_size;
                    var totalChunks = initR.json.data.total_chunks;
                    var chain = Promise.resolve();
                    for (var i = 0; i < totalChunks; i++) {
                        (function (idx) {
                            chain = chain.then(function () {
                                var start = idx * chunkSize;
                                var end = Math.min(v.size, start + chunkSize);
                                var slice = v.bytes.subarray(start, end);
                                return fetch(base + "/main/problems/media/upload/chunk?upload_id=" + encodeURIComponent(uploadId) + "&index=" + idx, {
                                    method: "POST",
                                    headers: { "Content-Type": "application/octet-stream" },
                                    credentials: "same-origin",
                                    body: slice
                                }).then(parseJsonResp).then(function (cr) {
                                    if (!cr.json || !cr.json.ok) throw new Error((cr.json && cr.json.error) || "chunk_failed");
                                });
                            });
                        })(i);
                    }
                    return chain;
                }).then(function () {
                    return fetch(base + "/main/problems/media/upload/commit", {
                        method: "POST",
                        headers: { "Content-Type": "application/json" },
                        credentials: "same-origin",
                        body: JSON.stringify({ upload_id: uploadId })
                    }).then(parseJsonResp);
                }).then(function (finR) {
                    if (!finR.json || !finR.json.ok) throw new Error((finR.json && finR.json.error) || "commit_failed");
                    return Object.assign({ ok: true }, finR.json.data);
                }).catch(function (err) {
                    if (uploadId) {
                        fetch(base + "/main/problems/media/upload/abort", {
                            method: "POST",
                            headers: { "Content-Type": "application/json" },
                            credentials: "same-origin",
                            body: JSON.stringify({ upload_id: uploadId })
                        }).catch(function () {});
                    }
                    return { ok: false, error: String(err && err.message || err), message: "分片上传失败：" + String(err && err.message || err) };
                });
            });
        }

        function uploadPackageZip(fileOrBytes, filename, onProgress) {
            var isBytes = fileOrBytes instanceof Uint8Array;
            var totalSize = isBytes ? fileOrBytes.length : Number(fileOrBytes && fileOrBytes.size || 0);
            var uploadId = "";

            function readChunk(start, end) {
                if (isBytes) return Promise.resolve(fileOrBytes.subarray(start, end));
                return fileOrBytes.slice(start, end).arrayBuffer().then(function (ab) { return new Uint8Array(ab); });
            }

            return Promise.resolve().then(function () {
                if (!fileOrBytes || !isFinite(totalSize) || totalSize <= 0) {
                    return { ok: false, error: "empty_package_file" };
                }
                return fetch(base + "/main/problems/package/upload/init", {
                    method: "POST",
                    headers: { "Content-Type": "application/json" },
                    credentials: "same-origin",
                    body: JSON.stringify({ filename: filename || "bank.zip", size: totalSize })
                }).then(parseJsonResp).then(function (initR) {
                    if (!initR.json || !initR.json.ok) return { ok: false, status: initR.status, error: (initR.json && initR.json.error) || "init_failed" };
                    uploadId = initR.json.data.upload_id;
                    var chunkSize = initR.json.data.chunk_size;
                    var totalChunks = initR.json.data.total_chunks;
                    var chain = Promise.resolve();
                    for (var i = 0; i < totalChunks; i++) {
                        (function (idx) {
                            chain = chain.then(function () {
                                var start = idx * chunkSize;
                                var end = Math.min(totalSize, start + chunkSize);
                                return readChunk(start, end).then(function (chunkBytes) {
                                    return fetch(base + "/main/problems/package/upload/chunk?upload_id=" + encodeURIComponent(uploadId) + "&index=" + idx, {
                                        method: "POST",
                                        headers: { "Content-Type": "application/octet-stream" },
                                        credentials: "same-origin",
                                        body: chunkBytes
                                    });
                                }).then(parseJsonResp).then(function (cr) {
                                    if (!cr.json || !cr.json.ok) throw new Error((cr.json && cr.json.error) || "chunk_failed");
                                    if (typeof onProgress === "function") onProgress(idx + 1, totalChunks);
                                });
                            });
                        })(i);
                    }
                    return chain.then(function () {
                        return fetch(base + "/main/problems/package/upload/finalize", {
                            method: "POST",
                            headers: { "Content-Type": "application/json" },
                            credentials: "same-origin",
                            body: JSON.stringify({ upload_id: uploadId })
                        }).then(parseJsonResp);
                    }).then(function (finR) {
                        if (!finR.json || !finR.json.ok) return { ok: false, status: finR.status, error: (finR.json && finR.json.error) || "finalize_failed", data: finR.json && finR.json.data };
                        return Object.assign({ ok: true }, finR.json.data);
                    });
                });
            }).catch(function (err) {
                if (uploadId) {
                    fetch(base + "/main/problems/package/abort", {
                        method: "POST",
                        headers: { "Content-Type": "application/json" },
                        credentials: "same-origin",
                        body: JSON.stringify({ upload_id: uploadId })
                    }).catch(function () {});
                }
                return { ok: false, error: String(err && err.message || err) };
            });
        }

        return {
            mode: "server",
            list: function (filters) {
                var qs = new URLSearchParams();
                Object.keys(filters || {}).forEach(function (k) {
                    if (filters[k] !== undefined && filters[k] !== null && filters[k] !== "") qs.set(k, String(filters[k]));
                });
                return fetch(base + "/main/problems/api/list?" + qs.toString(), { credentials: "same-origin" })
                    .then(parseJsonResp)
                    .then(function (r) {
                        if (!r.json || !r.json.ok) throw new Error((r.json && r.json.error) || ("HTTP " + r.status));
                        return r.json.data;
                    });
            },
            getItem: function (type, id) {
                return fetch(base + "/main/problems/api/item?type=" + encodeURIComponent(type) + "&id=" + encodeURIComponent(id), { credentials: "same-origin" })
                    .then(parseJsonResp)
                    .then(function (r) {
                        if (!r.json || !r.json.ok) throw new Error((r.json && r.json.error) || ("HTTP " + r.status));
                        return r.json.data;
                    });
            },
            createQuestion: function (q) {
                return fetch(base + "/main/problems/api/create", {
                    method: "POST",
                    headers: { "Content-Type": "application/json" },
                    credentials: "same-origin",
                    body: JSON.stringify(q)
                }).then(parseJsonResp);
            },
            updateQuestion: function (q, expectedHash) {
                var payload = Object.assign({}, q, { expected_hash: expectedHash });
                return fetch(base + "/main/problems/api/update", {
                    method: "POST",
                    headers: { "Content-Type": "application/json" },
                    credentials: "same-origin",
                    body: JSON.stringify(payload)
                }).then(parseJsonResp);
            },
            deleteQuestions: function (items, actor) {
                return fetch(base + "/main/problems/api/delete", {
                    method: "POST",
                    headers: { "Content-Type": "application/json" },
                    credentials: "same-origin",
                    body: JSON.stringify({ items: items, actor: actor || "" })
                }).then(parseJsonResp);
            },
            saveMedia: uploadMedia,
            getMediaUrl: function (filename) {
                return Promise.resolve(filename ? (base + "/main/problems/media/" + encodeURIComponent(filename)) : "");
            },
            uploadPackageZip: uploadPackageZip,
            mergePackage: function (packageId, resolutions, actor) {
                return fetch(base + "/main/problems/package/merge", {
                    method: "POST",
                    headers: { "Content-Type": "application/json" },
                    credentials: "same-origin",
                    body: JSON.stringify({ package_id: packageId, resolutions: resolutions || {}, actor: actor || "" })
                }).then(parseJsonResp);
            },
            abortPackage: function (packageId) {
                return fetch(base + "/main/problems/package/abort", {
                    method: "POST",
                    headers: { "Content-Type": "application/json" },
                    credentials: "same-origin",
                    body: JSON.stringify({ package_id: packageId })
                }).then(parseJsonResp);
            },
            getExportUrl: function (filters) {
                var qs = new URLSearchParams();
                Object.keys(filters || {}).forEach(function (k) {
                    if (filters[k] !== undefined && filters[k] !== null && filters[k] !== "") qs.set(k, String(filters[k]));
                });
                return base + "/main/problems/package/export" + (qs.toString() ? ("?" + qs.toString()) : "");
            },
            downloadExport: function (filters) {
                var qs = new URLSearchParams();
                Object.keys(filters || {}).forEach(function (k) {
                    if (filters[k] !== undefined && filters[k] !== null && filters[k] !== "") qs.set(k, String(filters[k]));
                });
                var url = base + "/main/problems/package/export" + (qs.toString() ? ("?" + qs.toString()) : "");
                return fetch(url, { credentials: "same-origin" }).then(function (resp) {
                    if (!resp.ok) {
                        return parseJsonResp(resp).then(function (r) {
                            return { ok: false, status: r.status, error: (r.json && (r.json.message || r.json.error)) || ("HTTP " + r.status) };
                        });
                    }
                    return resp.blob().then(function (blob) {
                        var cd = resp.headers.get("Content-Disposition") || "";
                        var m = /filename="([^"]+)"/i.exec(cd);
                        return { ok: true, blob: blob, filename: (m && m[1]) || "responder-bank.zip" };
                    });
                });
            }
        };
    }

    var root = global.ResponderEditor = global.ResponderEditor || {};
    root.stores = {
        createZipStore: createZipStore,
        createServerApiStore: createServerApiStore
    };
})(typeof window !== "undefined" ? window : globalThis);
