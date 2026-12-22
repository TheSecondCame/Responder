// editor_app.js : Responder 跨平台多媒体题目编辑器 UI（离线独立版 & /main/problems 嵌入版共用）
// 无 ES module import，兼容 file:// 与服务端静态托管，全部事件通过 addEventListener 绑定。

(function (global) {
    "use strict";

    var AUTHOR_KEY = "responder_editor_author";
    var COMPRESS_BYTES_THRESHOLD = 2 * 1024 * 1024;
    var COMPRESS_DIM_THRESHOLD = 1920;

    function esc(s) {
        return String(s == null ? "" : s)
            .replace(/&/g, "&amp;")
            .replace(/</g, "&lt;")
            .replace(/>/g, "&gt;")
            .replace(/"/g, "&quot;")
            .replace(/'/g, "&#39;");
    }

    function fmtBytes(n) {
        var b = Number(n || 0);
        if (b < 1024) return b + " B";
        if (b < 1024 * 1024) return (b / 1024).toFixed(1) + " KB";
        return (b / (1024 * 1024)).toFixed(2) + " MB";
    }

    function typeLabel(t) {
        if (t === 0) return "选择";
        if (t === 1) return "填空";
        if (t === 2) return "信息";
        return String(t);
    }

    function truncateUtf8Bytes(str, maxBytes) {
        var s = String(str || "");
        if (typeof TextEncoder !== "undefined") {
            var enc = new TextEncoder();
            if (enc.encode(s).length <= maxBytes) return s;
            var out = "";
            for (var i = 0; i < s.length; i++) {
                var cp = s.codePointAt(i);
                var ch = String.fromCodePoint(cp);
                if (cp > 0xFFFF) i++;
                if (enc.encode(out + ch).length > maxBytes) break;
                out += ch;
            }
            return out;
        }
        var bytes = 0;
        var acc = "";
        for (var j = 0; j < s.length; j++) {
            var code = s.codePointAt(j);
            var charLen = code <= 0x7F ? 1 : (code <= 0x7FF ? 2 : (code <= 0xFFFF ? 3 : 4));
            if (bytes + charLen > maxBytes) break;
            acc += String.fromCodePoint(code);
            bytes += charLen;
            if (code > 0xFFFF) j++;
        }
        return acc;
    }

    function getSavedAuthor() {
        try { return truncateUtf8Bytes(localStorage.getItem(AUTHOR_KEY) || "", 64); } catch (e) { return ""; }
    }

    function setSavedAuthor(v) {
        try { localStorage.setItem(AUTHOR_KEY, truncateUtf8Bytes(String(v || "").trim(), 64)); } catch (e) {}
    }

    function downloadBlob(blob, filename) {
        var url = URL.createObjectURL(blob);
        var a = document.createElement("a");
        a.href = url;
        a.download = filename;
        document.body.appendChild(a);
        a.click();
        setTimeout(function () {
            document.body.removeChild(a);
            URL.revokeObjectURL(url);
        }, 1200);
    }

    function downloadBytes(bytes, filename, mime) {
        downloadBlob(new Blob([bytes], { type: mime || "application/octet-stream" }), filename);
    }

    function cloneQuestion(q) {
        var copy = Object.assign({}, q);
        if (Array.isArray(q.options)) copy.options = q.options.slice(0, 4);
        if (Array.isArray(q.option_images)) copy.option_images = q.option_images.slice(0, 4);
        if (Array.isArray(q.info)) copy.info = q.info.slice(0, 4);
        if (Array.isArray(q.tags)) copy.tags = q.tags.slice();
        return copy;
    }

    function readFileBytes(file) {
        return file.arrayBuffer().then(function (ab) { return new Uint8Array(ab); });
    }

    function readImageDimensions(bytes, mime) {
        return new Promise(function (resolve) {
            if (!global.Image || !global.URL) { resolve(null); return; }
            var url = URL.createObjectURL(new Blob([bytes], { type: mime || "image/png" }));
            var img = new Image();
            img.onload = function () {
                var info = { width: img.naturalWidth, height: img.naturalHeight };
                URL.revokeObjectURL(url);
                resolve(info);
            };
            img.onerror = function () {
                URL.revokeObjectURL(url);
                resolve(null);
            };
            img.src = url;
        });
    }

    function compressImageBytes(bytes, mime, maxDim) {
        return new Promise(function (resolve, reject) {
            var url = URL.createObjectURL(new Blob([bytes], { type: mime || "image/png" }));
            var img = new Image();
            img.onload = function () {
                var w = img.naturalWidth;
                var h = img.naturalHeight;
                URL.revokeObjectURL(url);
                var scale = Math.min(1, maxDim / Math.max(w, h, 1));
                var tw = Math.max(1, Math.round(w * scale));
                var th = Math.max(1, Math.round(h * scale));
                var canvas = document.createElement("canvas");
                canvas.width = tw;
                canvas.height = th;
                var ctx = canvas.getContext("2d");
                ctx.drawImage(img, 0, 0, tw, th);

                function finish(blob, ext) {
                    if (!blob) { reject(new Error("压缩失败")); return; }
                    blob.arrayBuffer().then(function (ab) {
                        resolve({
                            bytes: new Uint8Array(ab),
                            width: tw,
                            height: th,
                            origWidth: w,
                            origHeight: h,
                            ext: ext,
                            mime: blob.type || (ext === "webp" ? "image/webp" : "image/jpeg")
                        });
                    }).catch(reject);
                }
                canvas.toBlob(function (webpBlob) {
                    if (webpBlob && webpBlob.type === "image/webp") {
                        finish(webpBlob, "webp");
                    } else {
                        canvas.toBlob(function (jpgBlob) {
                            finish(jpgBlob, "jpg");
                        }, "image/jpeg", 0.86);
                    }
                }, "image/webp", 0.86);
            };
            img.onerror = function () {
                URL.revokeObjectURL(url);
                reject(new Error("无法解码图片"));
            };
            img.src = url;
        });
    }

    function mount(opts) {
        var core = opts.core || global.ResponderEditor.core;
        var store = opts.store;
        var container = opts.container;
        var mode = opts.mode || (store && store.mode) || "offline";
        var onChange = typeof opts.onChange === "function" ? opts.onChange : function () {};

        var state = {
            items: [],
            allItems: [],
            filters: { type: "", level: "", status: "", has_media: "", tag: "", author: "", q: "" },
            selectedKey: "",
            draft: null,
            originalHash: "",
            originalItem: null,
            dirty: false,
            draftDirty: false,
            author: getSavedAuthor(),
            pasteTarget: "stem", // "stem" | "opt:0".."opt:3"
            showPreviewAnswer: true,
            toast: null,
            mediaUrlCache: new Map(),
            modalEl: null,
            lightboxEl: null,
            clipTimer: null,
            clipAudio: null,
            saving: false,
            serverTotal: 0,
            page: 1,
            pageSize: 20,
            listSeq: 0,
            selectSeq: 0,
            memWarnShown: false
        };

        container.classList.add("ed-root");

        function itemKey(q) {
            if (mode === "server") return String(q.type) + ":" + String(q.id);
            return String(q.uid || "");
        }

        function updateStatsText(stats) {
            if (!Array.isArray(stats)) return;
            var elStats = document.getElementById("problemStatsTableBody");
            if (!elStats) return;
            elStats.innerHTML = stats.map(function (r) {
                var total = Number(r.total || 0);
                var unused = Number(r.unused || 0);
                var draft = Number(r.draft || 0);
                var missingMedia = Number(r.missing_media || 0);
                var unusedMissingMedia = Number(r.unused_missing_media || 0);
                var used = Math.max(0, total - unused - draft - unusedMissingMedia);
                var pct = total > 0 ? Math.floor((100 * unused) / total) : 0;
                return "<tr><td>" + esc(r.name) + "</td><td>" + unused + " / " + total +
                    (draft > 0 ? (' <span class="badge bg-secondary-subtle text-secondary ms-1">草稿 ' + draft + '</span>') : '') +
                    (missingMedia > 0 ? (' <span class="badge bg-danger-subtle text-danger ms-1">缺媒体 ' + missingMedia + '</span>') : '') +
                    "</td><td>" + used + '</td><td><div class="progress" role="progressbar" style="height:8px;"><div class="progress-bar" style="width:' + pct + '%"></div></div></td></tr>';
            }).join("");
        }

        function setToast(msg, kind) {
            state.toast = msg ? { msg: msg, kind: kind || "info" } : null;
            renderToast();
        }

        function ensureMediaUrl(filename) {
            if (!filename) return Promise.resolve("");
            if (state.mediaUrlCache.has(filename)) return Promise.resolve(state.mediaUrlCache.get(filename));
            return store.getMediaUrl(filename).then(function (url) {
                if (url) state.mediaUrlCache.set(filename, url);
                return url || "";
            }).catch(function () { return ""; });
        }

        function stopClipPreview() {
            if (state.clipTimer) {
                clearInterval(state.clipTimer);
                state.clipTimer = null;
            }
            if (state.clipAudio) {
                try { state.clipAudio.pause(); } catch (e) {}
                state.clipAudio = null;
            }
        }

        function confirmDiscardDraftIfNeeded() {
            if (!state.draftDirty) return true;
            if (typeof global.confirm === "function") {
                return !!global.confirm("当前题目有未保存的修改，继续操作将丢弃这些修改。确定继续？");
            }
            return true;
        }

        function revokeUnreferencedBlobUrls() {
            if (mode !== "offline") return;
            var keep = Object.create(null);
            (state.allItems || []).forEach(function (q) {
                core.collectReferencedMedia(q).forEach(function (fn) { keep[fn] = true; });
            });
            if (state.draft) {
                core.collectReferencedMedia(state.draft).forEach(function (fn) { keep[fn] = true; });
            }
            state.mediaUrlCache.forEach(function (url, fn) {
                if (!keep[fn]) {
                    if (url && url.indexOf("blob:") === 0) {
                        try { URL.revokeObjectURL(url); } catch (e) {}
                    }
                    state.mediaUrlCache.delete(fn);
                }
            });
        }

        function syncLegacyHasMediaFlag() {
            if (mode !== "server") return;
            var form = document.getElementById("problemForm");
            if (!form) return;
            store.list({ has_media: "1", page: 1, page_size: 1 }).then(function (res) {
                form.setAttribute("data-has-media", Number(res && res.total || 0) > 0 ? "1" : "0");
            }).catch(function () {});
        }

        function revokeBlobUrls() {
            if (mode !== "offline") return;
            state.mediaUrlCache.forEach(function (url) {
                if (url && url.indexOf("blob:") === 0) {
                    try { URL.revokeObjectURL(url); } catch (e) {}
                }
            });
            state.mediaUrlCache.clear();
        }

        function buildShell() {
            container.innerHTML = [
                '<div class="ed-toolbar">',
                '  <div class="ed-toolbar-group">',
                '    <span class="ed-brand">Responder 出题编辑器 <span class="ed-mode-pill ' + (mode === "server" ? "is-server" : "") + '">' + (mode === "server" ? "服务端实时工作台" : "离线本地版") + '</span></span>',
                '    <span class="ed-dirty-badge ed-hidden" data-el="dirtyBadge">● 未导出修改</span>',
                '  </div>',
                '  <div class="ed-toolbar-group">',
                '    <label class="ed-author-wrap">署名 <input class="ed-input" type="text" maxlength="64" placeholder="昵称（可选）" data-el="authorInput"></label>',
                '    <button type="button" class="ed-btn ed-btn-primary ed-btn-sm" data-action="new-q" data-type="0">+ 选择题</button>',
                '    <button type="button" class="ed-btn ed-btn-sm" data-action="new-q" data-type="1">+ 填空题</button>',
                '    <button type="button" class="ed-btn ed-btn-sm" data-action="new-q" data-type="2">+ 信息题</button>',
                '    <button type="button" class="ed-btn ed-btn-sm" data-action="import-txt">导入 .txt</button>',
                '    <button type="button" class="ed-btn ed-btn-sm" data-action="import-zip">导入 .zip</button>',
                '    <button type="button" class="ed-btn ed-btn-sm" data-action="export-zip">导出 .zip</button>',
                (mode === "offline" ? '    <button type="button" class="ed-btn ed-btn-danger ed-btn-sm" data-action="clear-all">清空本地</button>' : ''),
                '    <input type="file" accept=".txt,text/plain" class="ed-hidden" data-el="txtFileInput">',
                '    <input type="file" accept=".zip,application/zip" class="ed-hidden" data-el="zipFileInput">',
                '  </div>',
                '</div>',
                '<div class="ed-toast ed-hidden" data-el="toast"></div>',
                '<div class="ed-workspace">',
                '  <section class="ed-pane">',
                '    <div class="ed-pane-header">',
                '      <h3 class="ed-pane-title">题目列表</h3>',
                '      <span class="ed-hint" data-el="listCount">0 题</span>',
                '    </div>',
                '    <div class="ed-filters">',
                '      <input class="ed-input" type="text" placeholder="搜索题干 / 答案 / 标签 / 署名 / UID" data-filter="q">',
                '      <div class="ed-filter-row-3">',
                '        <select class="ed-select" data-filter="type"><option value="">全部题型</option><option value="0">选择</option><option value="1">填空</option><option value="2">信息</option></select>',
                '        <select class="ed-select" data-filter="level"><option value="">全部难度</option><option value="0">未指定</option><option value="1">难度 1</option><option value="2">难度 2</option><option value="3">难度 3</option></select>',
                '        <select class="ed-select" data-filter="status"><option value="">全部状态</option><option value="ready">就绪</option><option value="draft">草稿</option></select>',
                '      </div>',
                '      <div class="ed-filter-row-3">',
                '        <select class="ed-select" data-filter="has_media"><option value="">全部媒体</option><option value="1">含媒体</option><option value="0">纯文字</option></select>',
                '        <input class="ed-input" type="text" placeholder="标签" data-filter="tag">',
                '        <input class="ed-input" type="text" placeholder="署名" data-filter="author">',
                '      </div>',
                '    </div>',
                '    <div class="ed-q-list" data-el="qList"></div>',
                '    <div class="ed-pagination ed-hidden" data-el="pagination"></div>',
                '  </section>',
                '  <section class="ed-pane">',
                '    <div class="ed-pane-header">',
                '      <h3 class="ed-pane-title" data-el="editorTitle">编辑题目</h3>',
                '      <div class="ed-toolbar-group">',
                '        <button type="button" class="ed-btn ed-btn-sm" data-action="dup-q" data-el="btnDup">复制为新题</button>',
                '        <button type="button" class="ed-btn ed-btn-danger ed-btn-sm" data-action="del-q" data-el="btnDel">删除</button>',
                '        <button type="button" class="ed-btn ed-btn-primary ed-btn-sm" data-action="save-q" data-el="btnSave">保存题目</button>',
                '      </div>',
                '    </div>',
                '    <div class="ed-pane-body" data-el="editorBody"></div>',
                '  </section>',
                '  <section class="ed-pane ed-preview-pane">',
                '    <div class="ed-pane-header">',
                '      <h3 class="ed-pane-title">16:9 投屏预览</h3>',
                '      <label class="ed-hint" style="cursor:pointer;display:flex;align-items:center;gap:4px;"><input type="checkbox" checked data-el="pvAnswerToggle"> 显示答案</label>',
                '    </div>',
                '    <div class="ed-pane-body">',
                '      <div class="ed-preview-stage" data-el="previewStage"></div>',
                '      <div class="ed-pv-meta" data-el="previewMeta"></div>',
                '    </div>',
                '  </section>',
                '</div>'
            ].join("\n");
        }

        function el(name) {
            return container.querySelector('[data-el="' + name + '"]');
        }

        function renderToast() {
            var box = el("toast");
            if (!box) return;
            if (!state.toast) {
                box.className = "ed-toast ed-hidden";
                box.textContent = "";
                return;
            }
            box.className = "ed-toast is-" + state.toast.kind;
            box.innerHTML = '<span>' + esc(state.toast.msg) + '</span><button type="button" class="ed-btn ed-btn-sm" data-action="dismiss-toast">关闭</button>';
        }

        function updateDirtyBadge() {
            var badge = el("dirtyBadge");
            if (!badge) return;
            if (mode === "offline" && state.dirty) {
                badge.classList.remove("ed-hidden");
            } else if (mode === "server" && state.draftDirty) {
                badge.textContent = "● 当前题未保存";
                badge.classList.remove("ed-hidden");
            } else {
                badge.textContent = "● 未导出修改";
                badge.classList.add("ed-hidden");
            }
        }

        function refreshList(keepSelection) {
            var seq = ++state.listSeq;
            var query = Object.assign({}, state.filters);
            if (mode === "server") {
                query.page = state.page;
                query.page_size = state.pageSize;
            }
            return store.list(query).then(function (res) {
                if (seq !== state.listSeq) return;
                state.items = Array.isArray(res.items) ? res.items : [];
                state.allItems = Array.isArray(res.allItems) ? res.allItems : state.items;
                state.serverTotal = Number(res.total || state.items.length);
                if (mode === "server" && state.page > 1 && state.items.length === 0 && state.serverTotal > 0) {
                    var maxPage = Math.max(1, Math.ceil(state.serverTotal / state.pageSize));
                    if (state.page > maxPage) {
                        state.page = maxPage;
                        return refreshList(keepSelection);
                    }
                }
                renderList();
                renderPagination();
                if (mode === "server" && Array.isArray(res.stats)) {
                    updateStatsText(res.stats);
                }
                var finalize = function () {
                    if (seq !== state.listSeq) return;
                    if (mode === "offline") revokeUnreferencedBlobUrls();
                    if (!keepSelection && !state.draft && state.items.length > 0) {
                        selectItem(state.items[0], true);
                    }
                    updateDirtyBadge();
                };
                if (mode === "offline" && typeof store.isDirty === "function") {
                    var memCheck = (!state.memWarnShown && typeof store.isMemoryFallback === "function")
                        ? store.isMemoryFallback().catch(function () { return false; })
                        : Promise.resolve(false);
                    return Promise.all([store.isDirty(), memCheck]).then(function (vals) {
                        if (seq !== state.listSeq) return;
                        state.dirty = !!vals[0];
                        if (vals[1] && !state.memWarnShown) {
                            state.memWarnShown = true;
                            setToast("当前浏览器无法使用 IndexedDB，草稿仅暂存在内存中，关闭页面将丢失，请及时导出 .zip！", "warn");
                        }
                        finalize();
                    });
                }
                finalize();
            }).catch(function (err) {
                if (seq !== state.listSeq) return;
                setToast("加载题目列表失败：" + (err && err.message || err), "error");
            });
        }

        function renderPagination() {
            var pager = el("pagination");
            if (!pager) return;
            if (mode !== "server" || state.serverTotal <= state.pageSize) {
                pager.classList.add("ed-hidden");
                pager.innerHTML = "";
                return;
            }
            var totalPages = Math.max(1, Math.ceil(state.serverTotal / state.pageSize));
            pager.classList.remove("ed-hidden");
            pager.innerHTML =
                '<button type="button" class="ed-btn ed-btn-sm" data-page="' + (state.page - 1) + '"' + (state.page <= 1 ? " disabled" : "") + '>上一页</button>' +
                '<span class="ed-hint">第 ' + state.page + ' / ' + totalPages + ' 页</span>' +
                '<button type="button" class="ed-btn ed-btn-sm" data-page="' + (state.page + 1) + '"' + (state.page >= totalPages ? " disabled" : "") + '>下一页</button>';
        }

        function renderList() {
            var listEl = el("qList");
            var countEl = el("listCount");
            if (countEl) {
                countEl.textContent = (mode === "server" && state.serverTotal > state.items.length)
                    ? (state.items.length + " / " + state.serverTotal + " 题")
                    : (state.items.length + " 题");
            }
            if (!listEl) return;
            if (!state.items.length) {
                listEl.innerHTML = '<div class="ed-empty">暂无符合条件的题目，点击上方按钮新建或导入 .zip / .txt。</div>';
                return;
            }
            var html = state.items.map(function (q) {
                var key = itemKey(q);
                var selected = key && key === state.selectedKey;
                var refs = core.collectReferencedMedia(q);
                var hasImg = !!q.image || (Array.isArray(q.option_images) && q.option_images.some(Boolean));
                var hasAud = !!q.audio;
                var stemText = String(q.content || "").trim();
                if (!stemText) {
                    stemText = hasAud && hasImg ? "（纯图片与音频题干）" : (hasAud ? "（纯音频题干）" : (hasImg ? "（纯图片题干）" : "（空题干）"));
                }
                var badges = '<span class="ed-badge is-type-' + q.type + '">' + typeLabel(q.type) + '</span>' +
                    '<span class="ed-badge">L' + (q.level == null ? 1 : q.level) + '</span>';
                if ((q.status || "ready") === "draft") badges += '<span class="ed-badge is-draft">草稿</span>';
                if (mode === "server" && Number(q.used || 0) > 0) badges += '<span class="ed-badge is-used">已用</span>';
                if (mode === "server" && Array.isArray(q.missing_media) && q.missing_media.length > 0) badges += '<span class="ed-badge is-missing">缺媒体</span>';
                if (hasImg) badges += '<span class="ed-badge is-media">图</span>';
                if (hasAud) badges += '<span class="ed-badge is-media">音</span>';
                return '<button type="button" class="ed-q-item' + (selected ? ' is-selected' : '') + '" data-select-key="' + esc(key) + '">' +
                    '  <div class="ed-q-item-top"><div class="ed-badges">' + badges + '</div>' +
                    (mode === "server" ? '<span class="ed-hint">#' + esc(q.id) + '</span>' : '') + '</div>' +
                    '  <div class="ed-q-item-stem">' + esc(stemText) + '</div>' +
                    '  <div class="ed-q-item-meta"><span>' + esc(q.author || "匿名") + '</span><span>' + (refs.length ? (refs.length + " 媒体") : "纯文字") + '</span></div>' +
                    '</button>';
            }).join("\n");
            listEl.innerHTML = html;
        }

        function isCurrentLocked() {
            return mode === "server" && state.originalItem && Number(state.originalItem.used || 0) > 0;
        }

        function selectItem(q, skipConfirm) {
            if (!skipConfirm && !confirmDiscardDraftIfNeeded()) return Promise.resolve();
            stopClipPreview();
            var seq = ++state.selectSeq;
            if (mode === "server" && q && q.id !== undefined && typeof store.getItem === "function") {
                return store.getItem(q.type, q.id).then(function (data) {
                    if (seq !== state.selectSeq) return;
                    var rec = data.item || data;
                    state.originalItem = rec;
                    state.originalHash = data.revision_hash || rec.revision_hash || "";
                    state.selectedKey = itemKey(rec);
                    state.draft = cloneQuestion(rec);
                    if (state.draft.type === 0 && !Array.isArray(state.draft.option_images)) {
                        state.draft.option_images = ["", "", "", ""];
                    }
                    state.draftDirty = false;
                    state.pasteTarget = "stem";
                    renderList();
                    renderEditor();
                    renderPreview();
                    updateDirtyBadge();
                }).catch(function (err) {
                    if (seq !== state.selectSeq) return;
                    setToast("读取题目详情失败：" + (err && err.message || err), "error");
                });
            }
            state.originalItem = q ? cloneQuestion(q) : null;
            state.originalHash = "";
            state.selectedKey = q ? itemKey(q) : "";
            state.draft = q ? cloneQuestion(q) : null;
            if (state.draft && state.draft.type === 0 && !Array.isArray(state.draft.option_images)) {
                state.draft.option_images = ["", "", "", ""];
            }
            state.draftDirty = false;
            state.pasteTarget = "stem";
            renderList();
            renderEditor();
            renderPreview();
            updateDirtyBadge();
            return Promise.resolve();
        }

        function createNewQuestion(type) {
            if (!confirmDiscardDraftIfNeeded()) return;
            stopClipPreview();
            state.selectSeq++;
            var q = core.createEmptyQuestion(type, state.author);
            state.originalItem = null;
            state.originalHash = "";
            state.selectedKey = "";
            state.draft = q;
            state.draftDirty = true;
            state.pasteTarget = "stem";
            renderList();
            renderEditor();
            renderPreview();
            updateDirtyBadge();
            setToast("已新建" + typeLabel(type) + "草稿，完善后点击“保存题目”。", "info");
        }

        function duplicateCurrent() {
            if (!state.draft) return;
            if (!confirmDiscardDraftIfNeeded()) return;
            stopClipPreview();
            state.selectSeq++;
            var dup = cloneQuestion(state.draft);
            dup.uid = core.generateUuidV4();
            delete dup.id;
            delete dup.used;
            dup.status = "draft";
            if (state.author) {
                dup.author = state.author;
                dup.updated_by = state.author;
            }
            state.originalItem = null;
            state.originalHash = "";
            state.selectedKey = "";
            state.draft = dup;
            state.draftDirty = true;
            renderList();
            renderEditor();
            renderPreview();
            updateDirtyBadge();
            setToast("已复制为新草稿（新 UID），修改后点击“保存题目”。", "info");
        }

        function renderEditor() {
            var body = el("editorBody");
            var title = el("editorTitle");
            var btnSave = el("btnSave");
            var btnDup = el("btnDup");
            var btnDel = el("btnDel");
            if (!body) return;

            var q = state.draft;
            if (!q) {
                title.textContent = "编辑题目";
                btnSave.disabled = true;
                btnDup.disabled = true;
                btnDel.disabled = true;
                body.innerHTML = '<div class="ed-empty">在左侧选择一道题目，或点击上方“+ 选择题 / + 填空题 / + 信息题”开始出题。</div>';
                return;
            }

            var locked = isCurrentLocked();
            var isNew = !state.originalItem;
            title.textContent = (isNew ? "新建" : "编辑") + typeLabel(q.type) + "题" + (!isNew && mode === "server" ? (" #" + state.originalItem.id) : "");
            btnSave.disabled = locked || state.saving;
            btnDup.disabled = false;
            btnDel.disabled = isNew || locked;

            var dis = locked ? " disabled" : "";
            var parts = [];
            if (locked) {
                parts.push('<div class="ed-banner is-danger">该题目已在比赛中使用（used ≠ 0），已锁定为只读。如需复用请点击“复制为新题”。</div>');
            }
            if (mode === "server" && Array.isArray(q.missing_media) && q.missing_media.length > 0) {
                parts.push('<div class="ed-banner is-danger">缺少媒体文件（' + esc(q.missing_media.join("、")) + '），该题已从可用题量与比赛抽题池中排除。请重新上传/替换对应媒体或恢复备份。</div>');
            }
            parts.push('<div class="ed-uid-line" style="margin-bottom:10px;">UID：' + esc(q.uid || "（保存时自动分配）") + '</div>');

            parts.push(
                '<div class="ed-form-grid">' +
                '  <label class="ed-field" style="margin:0;"><span class="ed-field-label">题型</span>' +
                '    <select class="ed-select" data-field="type"' + (isNew && !locked ? "" : " disabled") + '>' +
                '      <option value="0"' + (q.type === 0 ? " selected" : "") + '>选择题</option>' +
                '      <option value="1"' + (q.type === 1 ? " selected" : "") + '>填空题</option>' +
                '      <option value="2"' + (q.type === 2 ? " selected" : "") + '>信息题</option>' +
                '    </select></label>' +
                '  <label class="ed-field" style="margin:0;"><span class="ed-field-label">难度</span>' +
                '    <select class="ed-select" data-field="level"' + dis + '>' +
                '      <option value="0"' + (q.level === 0 ? " selected" : "") + '>0（未指定）</option>' +
                '      <option value="1"' + (q.level === 1 ? " selected" : "") + '>1（简单）</option>' +
                '      <option value="2"' + (q.level === 2 ? " selected" : "") + '>2（中等）</option>' +
                '      <option value="3"' + (q.level === 3 ? " selected" : "") + '>3（困难）</option>' +
                '    </select></label>' +
                '  <label class="ed-field" style="margin:0;"><span class="ed-field-label">状态</span>' +
                '    <select class="ed-select" data-field="status"' + dis + '>' +
                '      <option value="ready"' + ((q.status || "ready") === "ready" ? " selected" : "") + '>ready（可抽题）</option>' +
                '      <option value="draft"' + (q.status === "draft" ? " selected" : "") + '>draft（草稿）</option>' +
                '    </select></label>' +
                '</div>'
            );

            parts.push(
                '<div class="ed-field">' +
                '  <label class="ed-field-label"><span>题干文字</span><span class="ed-hint">纯图片或纯音频题干可留空；支持 Ctrl+V 粘贴图片</span></label>' +
                '  <textarea class="ed-textarea" data-field="content" data-paste-slot="stem" placeholder="输入题干文字..."' + dis + '>' + esc(q.content || "") + '</textarea>' +
                '</div>'
            );

            // 题干图片与音频槽位
            var stemImgTarget = state.pasteTarget === "stem";
            parts.push(
                '<div class="ed-media-row">' +
                '  <div class="ed-dropzone' + (stemImgTarget ? " is-paste-target" : "") + '" data-drop-slot="stem-image" data-paste-slot="stem">' +
                '    <div class="ed-dropzone-head"><span>题干图片 (≤10MB)</span>' +
                '      <span>' +
                (locked ? '' : '<button type="button" class="ed-btn ed-btn-sm" data-action="pick-media" data-slot="stem-image">选择</button> ') +
                (q.image && !locked ? '<button type="button" class="ed-btn ed-btn-danger ed-btn-sm" data-action="clear-media" data-slot="stem-image">移除</button>' : '') +
                '      </span></div>' +
                (q.image
                    ? '<img class="ed-media-thumb" data-media-src="' + esc(q.image) + '" data-lightbox="1" alt="题干图片"><span class="ed-hint">' + esc(q.image.slice(0, 12)) + '…</span>'
                    : '<div class="ed-hint">拖拽图片到此处，或聚焦后 Ctrl+V 粘贴（png/jpg/webp/gif）</div>') +
                '  </div>' +
                '  <div class="ed-dropzone" data-drop-slot="stem-audio">' +
                '    <div class="ed-dropzone-head"><span>题干音频 (≤50MB)</span>' +
                '      <span>' +
                (locked ? '' : '<button type="button" class="ed-btn ed-btn-sm" data-action="pick-media" data-slot="stem-audio">选择</button> ') +
                (q.audio && !locked ? '<button type="button" class="ed-btn ed-btn-danger ed-btn-sm" data-action="clear-media" data-slot="stem-audio">移除</button>' : '') +
                '      </span></div>' +
                (q.audio
                    ? '<div class="ed-audio-controls">' +
                      '  <audio controls preload="metadata" data-el="editorAudio" data-media-src="' + esc(q.audio) + '"></audio>' +
                      '  <div class="ed-clip-row">起(s) <input class="ed-input" type="number" step="0.1" min="0" data-field="audio_start" value="' + esc(q.audio_start || 0) + '"' + dis + '>' +
                      '  止(s) <input class="ed-input" type="number" step="0.1" min="0" data-field="audio_end" value="' + esc(q.audio_end || 0) + '"' + dis + '>' +
                      '  <button type="button" class="ed-btn ed-btn-sm" data-action="test-clip">试听片段</button></div>' +
                      '</div>'
                    : '<div class="ed-hint">拖拽音频到此处（mp3/wav/ogg/m4a），支持裁剪起止秒数</div>') +
                '  </div>' +
                '</div>'
            );

            if (q.type === 0) {
                var opts = Array.isArray(q.options) ? q.options : ["", "", "", ""];
                var oimgs = Array.isArray(q.option_images) ? q.option_images : ["", "", "", ""];
                parts.push('<div class="ed-field"><span class="ed-field-label"><span>选项（支持纯图片选项，至少文字或图片一项）</span><span class="ed-hint">选中选项框后 Ctrl+V 可粘贴到该选项</span></span>');
                for (var i = 0; i < 4; i++) {
                    var letter = String.fromCharCode(65 + i);
                    var isTarget = state.pasteTarget === ("opt:" + i);
                    parts.push(
                        '<div class="ed-option-card' + (isTarget ? " is-paste-target" : "") + '" data-drop-slot="opt:' + i + '" data-paste-slot="opt:' + i + '">' +
                        '  <div class="ed-option-top">' +
                        '    <span class="ed-opt-tag">' + letter + '</span>' +
                        '    <input class="ed-input" type="text" data-opt-text="' + i + '" data-paste-slot="opt:' + i + '" placeholder="选项 ' + letter + ' 文字（可留空仅用图片）" value="' + esc(opts[i] || "") + '"' + dis + '>' +
                        (locked ? '' : '<button type="button" class="ed-btn ed-btn-sm" data-action="pick-media" data-slot="opt:' + i + '">图片</button>') +
                        (oimgs[i] && !locked ? '<button type="button" class="ed-btn ed-btn-danger ed-btn-sm" data-action="clear-media" data-slot="opt:' + i + '">删图</button>' : '') +
                        '  </div>' +
                        (oimgs[i]
                            ? '<div class="ed-option-media-strip"><img class="ed-option-thumb" data-media-src="' + esc(oimgs[i]) + '" data-lightbox="1" alt="选项 ' + letter + '"><span class="ed-hint">' + esc(oimgs[i].slice(0, 12)) + '…</span></div>'
                            : '') +
                        '</div>'
                    );
                }
                parts.push('</div>');
                parts.push(
                    '<div class="ed-field"><span class="ed-field-label">正确答案</span>' +
                    '  <select class="ed-select" data-field="answer"' + dis + '>' +
                    ['A', 'B', 'C', 'D'].map(function (ch) {
                        return '<option value="' + ch + '"' + (String(q.answer || "").toUpperCase() === ch ? " selected" : "") + '>' + ch + '</option>';
                    }).join("") +
                    '  </select></div>'
                );
            } else if (q.type === 1) {
                parts.push(
                    '<div class="ed-field"><span class="ed-field-label">标准答案</span>' +
                    '  <input class="ed-input" type="text" data-field="answer" placeholder="输入答案..." value="' + esc(q.answer || "") + '"' + dis + '>' +
                    '</div>'
                );
            } else {
                var info = Array.isArray(q.info) ? q.info : ["", "", "", ""];
                parts.push('<div class="ed-field"><span class="ed-field-label">4 条递进线索（信息题仅使用文字线索）</span>');
                for (var ii = 0; ii < 4; ii++) {
                    parts.push(
                        '<div class="ed-option-top" style="margin-bottom:6px;">' +
                        '  <span class="ed-opt-tag">' + (ii + 1) + '</span>' +
                        '  <input class="ed-input" type="text" data-info-text="' + ii + '" placeholder="线索 ' + (ii + 1) + '" value="' + esc(info[ii] || "") + '"' + dis + '>' +
                        '</div>'
                    );
                }
                parts.push('</div>');
                parts.push(
                    '<div class="ed-field"><span class="ed-field-label">标准答案</span>' +
                    '  <input class="ed-input" type="text" data-field="answer" placeholder="输入答案..." value="' + esc(q.answer || "") + '"' + dis + '>' +
                    '</div>'
                );
            }

            parts.push(
                '<div class="ed-media-row">' +
                '  <label class="ed-field" style="margin:0;"><span class="ed-field-label">标签（逗号分隔，最多 16 个）</span>' +
                '    <input class="ed-input" type="text" data-field="tags" placeholder="例如：音游,听歌识曲" value="' + esc((q.tags || []).join(", ")) + '"' + dis + '></label>' +
                '  <label class="ed-field" style="margin:0;"><span class="ed-field-label">出题署名</span>' +
                '    <input class="ed-input" type="text" data-field="author" maxlength="64" placeholder="作者昵称（可选）" value="' + esc(q.author || "") + '"' + dis + '></label>' +
                '</div>' +
                '<div class="ed-field" style="margin-top:10px;"><span class="ed-field-label"><span>备注 / 解析（仅编辑可见，投屏不展示，≤8KB）</span></span>' +
                '  <textarea class="ed-textarea" data-field="notes" placeholder="记录答案来源、音频版权或 AI 审校说明..."' + dis + '>' + esc(q.notes || "") + '</textarea>' +
                '</div>' +
                '<input type="file" class="ed-hidden" data-el="slotFileInput">'
            );

            body.innerHTML = parts.join("\n");
            hydrateMediaElements(body);
        }

        function hydrateMediaElements(rootEl) {
            var nodes = rootEl.querySelectorAll("[data-media-src]");
            nodes.forEach(function (node) {
                var fn = node.getAttribute("data-media-src");
                if (!fn) return;
                ensureMediaUrl(fn).then(function (url) {
                    if (!url) return;
                    if (node.getAttribute("data-media-src") !== fn) return;
                    if (node.src !== url) node.src = url;
                });
            });
        }

        function renderPreview() {
            var stage = el("previewStage");
            var meta = el("previewMeta");
            if (!stage) return;
            var q = state.draft;
            if (!q) {
                stage.innerHTML = '<div class="ed-empty" style="margin:auto;">选择或新建题目后在此实时预览 16:9 比赛大屏效果</div>';
                if (meta) meta.innerHTML = "";
                return;
            }
            var hasOptImg = q.type === 0 && Array.isArray(q.option_images) && q.option_images.some(Boolean);
            var parts = [
                '<div class="ed-preview-card-head"><span>比赛投屏预览（' + typeLabel(q.type) + ' · L' + (q.level || 1) + '）</span><span>不含备注</span></div>',
                '<div class="ed-preview-content">'
            ];
            if (q.content && q.content.trim()) {
                parts.push('<div class="ed-pv-stem">' + esc(q.content) + '</div>');
            }
            if (q.image || q.audio) {
                parts.push('<div class="ed-pv-stem-media">');
                if (q.image) {
                    parts.push('<img class="ed-pv-stem-img" data-media-src="' + esc(q.image) + '" data-lightbox="1" alt="题干图">');
                }
                if (q.audio) {
                    var clip = (Number(q.audio_start || 0) > 0 || Number(q.audio_end || 0) > 0)
                        ? ("片段 " + (q.audio_start || 0) + "s – " + (q.audio_end || "末尾") + "s")
                        : "完整音频";
                    parts.push('<div class="ed-pv-audio-bar"><span>音频</span><audio controls preload="metadata" style="flex:1;height:28px;" data-media-src="' + esc(q.audio) + '"></audio><span class="ed-hint">' + esc(clip) + '</span></div>');
                }
                parts.push('</div>');
            }
            if (q.type === 0) {
                var opts = Array.isArray(q.options) ? q.options : ["", "", "", ""];
                var oimgs = Array.isArray(q.option_images) ? q.option_images : ["", "", "", ""];
                parts.push('<div class="ed-pv-options' + (hasOptImg ? " is-grid-2x2" : "") + '">');
                for (var i = 0; i < 4; i++) {
                    var letter = String.fromCharCode(65 + i);
                    var pureImg = oimgs[i] && !String(opts[i] || "").trim();
                    parts.push('<div class="ed-pv-option' + (pureImg ? " is-pure-img" : "") + '"><div class="ed-pv-option-row"><span class="ed-opt-tag" style="width:20px;height:20px;font-size:11px;">' + letter + '</span>' +
                        (opts[i] ? '<span style="word-break:break-word;">' + esc(opts[i]) + '</span>' : '') + '</div>' +
                        (oimgs[i] ? '<img class="ed-pv-opt-img" data-media-src="' + esc(oimgs[i]) + '" data-lightbox="1" alt="选项 ' + letter + '">' : '') +
                        '</div>');
                }
                parts.push('</div>');
            } else if (q.type === 2) {
                var info = Array.isArray(q.info) ? q.info : ["", "", "", ""];
                parts.push('<div class="ed-pv-options">');
                for (var ii = 0; ii < 4; ii++) {
                    parts.push('<div class="ed-pv-option"><div class="ed-pv-option-row"><span class="ed-opt-tag" style="width:20px;height:20px;font-size:11px;">' + (ii + 1) + '</span><span>' + esc(info[ii] || "（待填线索）") + '</span></div></div>');
                }
                parts.push('</div>');
            }
            if (state.showPreviewAnswer) {
                parts.push('<div class="ed-pv-answer">参考答案：' + esc(q.answer || "（未填）") + '</div>');
            }
            parts.push('</div>');
            stage.innerHTML = parts.join("\n");
            hydrateMediaElements(stage);

            if (meta) {
                var refs = core.collectReferencedMedia(q);
                meta.innerHTML =
                    '<div>状态：<strong>' + esc(q.status || "ready") + '</strong> · 署名：' + esc(q.author || "匿名") +
                    (q.updated_by ? (' · 最近修改：' + esc(q.updated_by)) : '') + '</div>' +
                    '<div>媒体引用：' + (refs.length ? (refs.length + " 个（含去重内容哈希）") : "无") + ' · 布局：' + (hasOptImg ? "2×2 图文网格" : "标准单列") + '</div>' +
                    (q.notes ? '<div class="ed-hint">备注已保存（仅编辑端可见，不会出现在大屏或导出的比赛卡中）</div>' : '');
            }
        }

        function updatePasteTargetHighlights() {
            var body = el("editorBody");
            if (!body) return;
            body.querySelectorAll("[data-paste-slot]").forEach(function (node) {
                var s = node.getAttribute("data-paste-slot");
                if (node.classList.contains("ed-dropzone") || node.classList.contains("ed-option-card")) {
                    node.classList.toggle("is-paste-target", s === state.pasteTarget);
                }
            });
        }

        function assignMediaToSlot(slot, filename) {
            if (!state.draft || isCurrentLocked()) return;
            if (slot === "stem-audio") stopClipPreview();
            if (slot === "stem-image") state.draft.image = filename;
            else if (slot === "stem-audio") state.draft.audio = filename;
            else if (slot.indexOf("opt:") === 0) {
                var idx = parseInt(slot.slice(4), 10);
                if (!Array.isArray(state.draft.option_images)) state.draft.option_images = ["", "", "", ""];
                if (idx >= 0 && idx < 4) state.draft.option_images[idx] = filename;
            }
            state.draftDirty = true;
            updateDirtyBadge();
            renderEditor();
            renderPreview();
            if (mode === "offline") revokeUnreferencedBlobUrls();
        }

        function closeModal() {
            var cb = state.modalOnClose;
            state.modalOnClose = null;
            if (state.modalEl) {
                state.modalEl.remove();
                state.modalEl = null;
            }
            if (typeof cb === "function") {
                try { cb(); } catch (e) {}
            }
        }

        function openModal(titleText, bodyHtml, footerButtons, wide, onClose) {
            closeModal();
            state.modalOnClose = typeof onClose === "function" ? onClose : null;
            var bd = document.createElement("div");
            bd.className = "ed-modal-backdrop";
            bd.innerHTML =
                '<div class="ed-modal' + (wide ? " is-wide" : "") + '" role="dialog" aria-modal="true">' +
                '  <div class="ed-modal-header"><h3 class="ed-modal-title">' + esc(titleText) + '</h3>' +
                '    <button type="button" class="ed-btn ed-btn-sm" data-modal-close="1">关闭</button></div>' +
                '  <div class="ed-modal-body">' + bodyHtml + '</div>' +
                '  <div class="ed-modal-footer"></div>' +
                '</div>';
            var footer = bd.querySelector(".ed-modal-footer");
            (footerButtons || []).forEach(function (cfg) {
                var btn = document.createElement("button");
                btn.type = "button";
                btn.className = "ed-btn " + (cfg.cls || "");
                btn.textContent = cfg.label;
                btn.addEventListener("click", function () { cfg.onClick(bd); });
                footer.appendChild(btn);
            });
            bd.querySelector("[data-modal-close]").addEventListener("click", closeModal);
            bd.addEventListener("click", function (ev) { if (ev.target === bd) closeModal(); });
            document.body.appendChild(bd);
            state.modalEl = bd;
            return bd;
        }

        function openLightbox(src) {
            closeLightbox();
            if (!src) return;
            var lb = document.createElement("div");
            lb.className = "ed-lightbox";
            lb.innerHTML = '<button type="button" class="ed-btn ed-lightbox-close">关闭 (Esc)</button><img src="' + esc(src) + '" alt="放大预览">';
            lb.querySelector("button").addEventListener("click", closeLightbox);
            lb.addEventListener("click", function (ev) { if (ev.target === lb) closeLightbox(); });
            document.body.appendChild(lb);
            state.lightboxEl = lb;
        }

        function closeLightbox() {
            if (state.lightboxEl) {
                state.lightboxEl.remove();
                state.lightboxEl = null;
            }
        }

        function handleIncomingMediaFile(file, slot) {
            if (!file || !state.draft || isCurrentLocked()) return;
            var isAudioSlot = slot === "stem-audio";
            var ext = core.normalizeExtension(file.name || "");
            if (!ext && file.type) {
                if (file.type === "image/png") ext = "png";
                else if (file.type === "image/jpeg") ext = "jpg";
                else if (file.type === "image/webp") ext = "webp";
                else if (file.type === "image/gif") ext = "gif";
            }
            var fallbackName = file.name || ("pasted." + (ext || "png"));
            readFileBytes(file).then(function (bytes) {
                return core.validateMediaBytes(fallbackName, file.type, bytes).then(function (v) {
                    if (!v.ok) {
                        // 超限图片允许先进入压缩弹窗
                        if (v.error === "image_too_large" && !isAudioSlot) {
                            if (core.normalizeExtension(fallbackName) === "gif" || String(file.type || "").toLowerCase() === "image/gif") {
                                setToast("GIF 动图超过 10 MB 上限，压缩后会转为静态图。", "warn");
                            }
                            return openImageCompressDialog(bytes, file.type || "image/png", fallbackName, slot, null, false);
                        }
                        setToast(v.message || v.error, "error");
                        return;
                    }
                    if (isAudioSlot && !core.isAudioExt(v.ext)) {
                        setToast("此槽位仅接受音频文件（mp3/wav/ogg/m4a）。", "error");
                        return;
                    }
                    if (!isAudioSlot && !core.isImageExt(v.ext)) {
                        setToast("此槽位仅接受图片文件（png/jpg/webp/gif）。", "error");
                        return;
                    }
                    if (!isAudioSlot && v.ext !== "gif") {
                        return readImageDimensions(bytes, v.mime_type).then(function (dims) {
                            var needsCompress = bytes.length > COMPRESS_BYTES_THRESHOLD ||
                                (dims && (dims.width > COMPRESS_DIM_THRESHOLD || dims.height > COMPRESS_DIM_THRESHOLD));
                            if (needsCompress) {
                                return openImageCompressDialog(bytes, v.mime_type, fallbackName, slot, dims, true);
                            }
                            return persistMedia(fallbackName, v.mime_type, bytes, slot);
                        });
                    }
                    return persistMedia(fallbackName, v.mime_type, bytes, slot);
                });
            }).catch(function (err) {
                setToast("读取媒体文件失败：" + (err && err.message || err), "error");
            });
        }

        function persistMedia(filename, mime, bytes, slot) {
            setToast("正在保存媒体文件...", "info");
            return store.saveMedia(filename, mime, bytes).then(function (res) {
                if (!res || !res.ok) {
                    setToast((res && (res.message || res.error)) || "保存媒体失败", "error");
                    return;
                }
                assignMediaToSlot(slot, res.filename);
                setToast("媒体已添加：" + res.filename.slice(0, 12) + "…（" + fmtBytes(res.size) + "）", "success");
            }).catch(function (err) {
                setToast("保存媒体失败：" + (err && err.message || err), "error");
            });
        }

        function openImageCompressDialog(bytes, mime, filename, slot, dims, allowOriginal) {
            var dimText = dims ? (dims.width + " × " + dims.height) : "未知尺寸";
            var previewText = '<p>检测到图片较大（<strong>' + fmtBytes(bytes.length) + '</strong>，' + esc(dimText) + '）。建议缩放至长边 ≤ 1920px 并转为 WebP/JPEG 以加速投屏加载和题库包传输。</p>' +
                '<div data-el="cmpResult" class="ed-hint">正在计算压缩预览...</div>';
            var compressed = null;
            var buttons = [];
            if (allowOriginal) {
                buttons.push({
                    label: "按原图保存 (" + fmtBytes(bytes.length) + ")",
                    onClick: function () {
                        closeModal();
                        persistMedia(filename, mime, bytes, slot);
                    }
                });
            }
            buttons.push({
                label: "压缩并保存",
                cls: "ed-btn-primary",
                onClick: function () {
                    if (!compressed) return;
                    closeModal();
                    var baseName = filename.replace(/\.[^.]+$/, "") + "." + compressed.ext;
                    persistMedia(baseName, compressed.mime, compressed.bytes, slot);
                }
            });
            var modal = openModal("图片压缩建议", previewText, buttons);
            var statusEl = modal.querySelector('[data-el="cmpResult"]');
            var saveBtn = modal.querySelector(".ed-btn-primary");
            if (saveBtn) saveBtn.disabled = true;
            compressImageBytes(bytes, mime, COMPRESS_DIM_THRESHOLD).then(function (res) {
                compressed = res;
                if (statusEl) {
                    var ratio = bytes.length > 0 ? Math.round((1 - res.bytes.length / bytes.length) * 100) : 0;
                    statusEl.innerHTML = '压缩后：<strong>' + fmtBytes(res.bytes.length) + '</strong>（' + res.width + ' × ' + res.height + '，.' + res.ext + '，' + (ratio >= 0 ? ("减少 " + ratio + "%") : "体积略增") + '）';
                }
                if (saveBtn) saveBtn.disabled = false;
            }).catch(function (err) {
                if (statusEl) statusEl.textContent = "自动压缩失败：" + (err && err.message || err);
            });
        }

        function saveCurrentQuestion() {
            if (!state.draft || isCurrentLocked() || state.saving) return;
            var q = cloneQuestion(state.draft);
            if (!q.uid) q.uid = core.generateUuidV4();
            if (state.author) {
                if (!q.author) q.author = state.author;
                q.updated_by = state.author;
            }
            var v = core.validateQuestion(q);
            if (!v.ok) {
                setToast("校验未通过：" + v.message, "error");
                return;
            }

            state.saving = true;
            renderEditor();

            if (mode === "offline") {
                store.saveQuestion(q).then(function (saved) {
                    state.saving = false;
                    state.originalItem = cloneQuestion(saved);
                    state.selectedKey = itemKey(saved);
                    state.draft = cloneQuestion(saved);
                    state.draftDirty = false;
                    setToast("已保存到本地 IndexedDB（请及时导出 .zip 备份）。", "success");
                    return refreshList(true).then(function () {
                        renderEditor();
                        renderPreview();
                        onChange({ action: "save", question: saved });
                    });
                }).catch(function (err) {
                    state.saving = false;
                    renderEditor();
                    setToast("保存失败：" + (err && err.message || err), "error");
                });
                return;
            }

            // Server API mode
            var isNew = !state.originalItem;
            var req = isNew ? store.createQuestion(q) : store.updateQuestion(q, state.originalHash);
            req.then(function (r) {
                state.saving = false;
                if (!r.json || !r.json.ok) {
                    var errCode = (r.json && r.json.error) || ("HTTP " + r.status);
                    if (r.status === 409 && (errCode === "conflict" || errCode === "revision_conflict")) {
                        var conflictData = (r.json && r.json.data) || {};
                        var latestHash = conflictData.current_revision_hash || conflictData.revision_hash || "";
                        if (!conflictData.current && typeof store.getItem === "function") {
                            store.getItem(q.type, q.id).then(function (latestRec) {
                                openRevisionConflictModal(q, { current: latestRec, revision_hash: latestRec.revision_hash || latestHash });
                            }).catch(function () {
                                openRevisionConflictModal(q, { current: null, revision_hash: latestHash });
                            });
                        } else {
                            openRevisionConflictModal(q, { current: conflictData.current || null, revision_hash: latestHash });
                        }
                        renderEditor();
                        return;
                    }
                    if (r.status === 409 && errCode === "problem_in_use") {
                        setToast("保存被拒绝：该题目已在比赛中使用。", "error");
                    } else {
                        setToast("保存失败：" + errCode, "error");
                    }
                    renderEditor();
                    return;
                }
                var data = r.json.data || {};
                var rec = data.item || (data.id !== undefined ? data : q);
                state.originalItem = rec;
                state.originalHash = data.revision_hash || rec.revision_hash || "";
                state.selectedKey = itemKey(rec);
                state.draft = cloneQuestion(rec);
                if (state.draft.type === 0 && !Array.isArray(state.draft.option_images)) {
                    state.draft.option_images = ["", "", "", ""];
                }
                state.draftDirty = false;
                setToast(isNew ? "题目已创建并写入题库。" : "题目修改已保存。", "success");
                return refreshList(true).then(function () {
                    renderEditor();
                    renderPreview();
                    syncLegacyHasMediaFlag();
                    onChange({ action: isNew ? "create" : "update", question: rec });
                });
            }).catch(function (err) {
                state.saving = false;
                renderEditor();
                setToast("网络错误：" + (err && err.message || err), "error");
            });
        }

        function openRevisionConflictModal(localDraft, conflictData) {
            var latest = (conflictData && conflictData.current) || null;
            var latestHash = (conflictData && conflictData.revision_hash) || "";
            var html = '<p>检测到其他编辑者刚修改了这道题。你的草稿<strong>已保留</strong>，请选择处理方式：</p>' +
                '<div class="ed-conflict-compare">' +
                '  <div class="ed-conflict-side"><h4>你的本地草稿</h4><div>' + esc(localDraft.content || "（纯媒体）") + '</div><div class="ed-hint">答案：' + esc(localDraft.answer) + '</div></div>' +
                '  <div class="ed-conflict-side"><h4>服务端最新版本</h4><div>' + esc((latest && latest.content) || "（请刷新查看）") + '</div><div class="ed-hint">答案：' + esc((latest && latest.answer) || "") + '</div></div>' +
                '</div>';
            openModal("版本冲突 (409)", html, [
                {
                    label: "放弃我的草稿，载入最新",
                    onClick: function () {
                        closeModal();
                        if (latest) {
                            state.originalItem = latest;
                            state.originalHash = latestHash;
                            state.draft = cloneQuestion(latest);
                            state.draftDirty = false;
                            renderEditor();
                            renderPreview();
                            updateDirtyBadge();
                        } else {
                            refreshList(true);
                        }
                    }
                },
                {
                    label: "保留草稿并基于最新重试覆盖",
                    cls: "ed-btn-primary",
                    onClick: function () {
                        closeModal();
                        if (latestHash) state.originalHash = latestHash;
                        saveCurrentQuestion();
                    }
                }
            ]);
        }

        function deleteCurrentQuestion() {
            if (!state.draft || !state.originalItem || isCurrentLocked()) return;
            var title = String(state.draft.content || state.draft.uid || "").slice(0, 40);
            openModal("确认删除题目", '<p>确定要删除题目 <strong>' + esc(title || "（纯媒体题）") + '</strong> 吗？此操作无法撤销。</p>', [
                { label: "取消", onClick: closeModal },
                {
                    label: "确认删除",
                    cls: "ed-btn-danger",
                    onClick: function () {
                        closeModal();
                        var prom = mode === "offline"
                            ? store.deleteQuestion(state.originalItem.uid)
                            : store.deleteQuestions([{
                                type: state.originalItem.type,
                                id: state.originalItem.id,
                                expected_hash: state.originalHash
                            }], state.author).then(function (r) {
                                if (!r.json || !r.json.ok) throw new Error((r.json && r.json.error) || ("HTTP " + r.status));
                            });
                        prom.then(function () {
                            stopClipPreview();
                            state.originalItem = null;
                            state.originalHash = "";
                            state.selectedKey = "";
                            state.draft = null;
                            state.draftDirty = false;
                            setToast("题目已删除。", "success");
                            return refreshList(true).then(function () {
                                renderEditor();
                                renderPreview();
                                syncLegacyHasMediaFlag();
                                onChange({ action: "delete" });
                            });
                        }).catch(function (err) {
                            setToast("删除失败：" + (err && err.message || err), "error");
                        });
                    }
                }
            ]);
        }

        function handleTxtImport(file) {
            if (!file) return;
            file.text().then(function (txt) {
                var parsed = core.parseLegacyTxt(txt, state.author);
                if (!parsed.ok) {
                    setToast("导入 .txt 失败：" + parsed.error, "error");
                    return;
                }
                var html = '<p>解析成功，共 <strong>' + parsed.questions.length + '</strong> 道题目。' +
                    (parsed.warnings.length ? ('<br><span style="color:#B45309;">' + esc(parsed.warnings.join("；")) + '</span>') : '') +
                    '</p><div class="ed-hint">点击“确认导入”将追加到当前题库。</div>';
                openModal("确认导入旧版 .txt", html, [
                    { label: "取消", onClick: closeModal },
                    {
                        label: "确认导入 " + parsed.questions.length + " 题",
                        cls: "ed-btn-primary",
                        onClick: function () {
                            closeModal();
                            var chain = Promise.resolve();
                            var okCount = 0;
                            var failCount = 0;
                            parsed.questions.forEach(function (q) {
                                chain = chain.then(function () {
                                    if (mode === "offline") {
                                        return store.saveQuestion(q).then(function () { okCount++; }).catch(function () { failCount++; });
                                    }
                                    return store.createQuestion(q).then(function (r) {
                                        if (r.json && r.json.ok) okCount++;
                                        else failCount++;
                                    }).catch(function () { failCount++; });
                                });
                            });
                            chain.then(function () {
                                setToast("导入完成：成功 " + okCount + " 题" + (failCount ? ("，失败 " + failCount + " 题") : "") + "。", failCount ? "warn" : "success");
                                return refreshList(true).then(function () { onChange({ action: "import_txt", count: okCount }); });
                            }).catch(function (err) {
                                setToast("导入 .txt 失败：" + (err && err.message || err), "error");
                            });
                        }
                    }
                ]);
            }).catch(function (err) {
                setToast("读取 .txt 失败：" + (err && err.message || err), "error");
            });
        }

        function handleZipImport(file) {
            if (!file) return;
            if (mode === "server") {
                setToast("正在分片上传并校验题库包...", "info");
                store.uploadPackageZip(file, file.name, function (done, total) {
                    setToast("正在上传题库包分片 " + done + " / " + total + "...", "info");
                }).then(function (res) {
                    if (!res || !res.ok) {
                        setToast("上传/校验题库包失败：" + ((res && (res.error || res.message)) || "unknown"), "error");
                        return;
                    }
                    openServerMergeModal(res);
                }).catch(function (err) {
                    setToast("上传/校验题库包失败：" + (err && err.message || err), "error");
                });
                return;
            }
            readFileBytes(file).then(function (bytes) {
                return core.importPackageZip(bytes, global.fflate);
            }).then(function (res) {
                if (res.badMedia && res.badMedia.length) {
                    setToast("题库包包含损坏或伪造媒体：" + res.badMedia.map(function (b) { return b.entry + "(" + b.error + ")"; }).join(", "), "error");
                    return;
                }
                if (res.error) {
                    setToast(res.message || res.error, "error");
                    return;
                }
                if (res.invalidQuestions && res.invalidQuestions.length) {
                    setToast("题库包包含 " + res.invalidQuestions.length + " 道无效题目，已终止导入。", "error");
                    return;
                }
                if (res.missingMedia && res.missingMedia.length) {
                    setToast("题库包缺少引用媒体文件：" + res.missingMedia.join(", "), "error");
                    return;
                }
                if (res.duplicateUids && res.duplicateUids.length) {
                    setToast("题库包包含重复 UID：" + res.duplicateUids.join(", "), "error");
                    return;
                }
                if (!res.ok) {
                    setToast(res.message || "题库包校验未通过，已终止导入。", "error");
                    return;
                }
                openOfflineMergeModal(res);
            }).catch(function (err) {
                setToast("解析 .zip 失败：" + (err && err.message || err), "error");
            });
        }

        function renderConflictSide(label, q, previewUrls, useLazyMediaSrc) {
            var stem = String(q.content || "").trim() || "（纯媒体题干）";
            var imgSrc = (previewUrls && q.image && previewUrls[q.image]) || "";
            var audSrc = (previewUrls && q.audio && previewUrls[q.audio]) || "";
            var imgAttr = imgSrc ? ('src="' + esc(imgSrc) + '"') : (useLazyMediaSrc && q.image ? ('data-media-src="' + esc(q.image) + '"') : '');
            var audAttr = audSrc ? ('src="' + esc(audSrc) + '"') : (useLazyMediaSrc && q.audio ? ('data-media-src="' + esc(q.audio) + '"') : '');
            var img = q.image ? ('<div class="ed-hint">图：' + esc(q.image.slice(0, 10)) + '…' +
                (imgAttr ? (' <img class="ed-option-thumb" ' + imgAttr + ' data-lightbox="1" alt="图">') : '') + '</div>') : '';
            var aud = q.audio ? ('<div class="ed-hint">音：' + esc(q.audio.slice(0, 10)) + '…' +
                (audAttr ? (' <audio controls preload="metadata" style="width:100%;height:30px;margin-top:4px;" ' + audAttr + '></audio>') : '') + '</div>') : '';
            return '<div class="ed-conflict-side"><h4>' + esc(label) + '</h4>' +
                '<div>' + esc(stem) + '</div>' +
                '<div class="ed-hint">题型：' + typeLabel(q.type) + ' · 难度：' + (q.level || 1) + ' · 答案：' + esc(q.answer || "") + '</div>' +
                img + aud + '</div>';
        }

        function openOfflineMergeModal(pkg) {
            var existingMap = {};
            state.allItems.forEach(function (it) { existingMap[it.uid] = it; });
            var conflicts = [];
            var fresh = [];
            pkg.questions.forEach(function (q) {
                if (existingMap[q.uid]) conflicts.push({ incoming: q, existing: existingMap[q.uid] });
                else fresh.push(q);
            });
            var resolutions = {};
            conflicts.forEach(function (c) { resolutions[c.incoming.uid] = "keep"; });
            var tempUrls = [];
            var incomingPreviewMap = {};
            Object.keys(pkg.mediaMap || {}).forEach(function (fn) {
                try {
                    var u = URL.createObjectURL(new Blob([pkg.mediaMap[fn]], { type: core.mimeForExt(fn) }));
                    incomingPreviewMap[fn] = u;
                    tempUrls.push(u);
                } catch (e) {}
            });
            var cleanupTempUrls = function () {
                tempUrls.forEach(function (u) { try { URL.revokeObjectURL(u); } catch (e) {} });
                tempUrls = [];
            };

            var html = '<p>包内共 <strong>' + pkg.questions.length + '</strong> 题、媒体 <strong>' + Object.keys(pkg.mediaMap).length + '</strong> 个。' +
                '新增 <strong>' + fresh.length + '</strong> 题，UID 冲突 <strong>' + conflicts.length + '</strong> 题。</p>';
            if (conflicts.length) {
                html += '<div style="margin-bottom:8px;display:flex;gap:6px;flex-wrap:wrap;">' +
                    '<button type="button" class="ed-btn ed-btn-sm" data-bulk="keep">全部保留本地</button>' +
                    '<button type="button" class="ed-btn ed-btn-sm" data-bulk="overwrite">全部覆盖本地</button>' +
                    '<button type="button" class="ed-btn ed-btn-sm" data-bulk="save_as_new">全部另存新题</button></div>';
                conflicts.forEach(function (c) {
                    html += '<div class="ed-conflict-card">' +
                        '<div class="ed-uid-line">UID：' + esc(c.incoming.uid) + '</div>' +
                        '<div class="ed-conflict-compare">' +
                        renderConflictSide("本地现有", c.existing, null, true) +
                        renderConflictSide("导入包内", c.incoming, incomingPreviewMap, false) +
                        '</div>' +
                        '<select class="ed-select" data-res-uid="' + esc(c.incoming.uid) + '">' +
                        '<option value="keep">保留本地</option>' +
                        '<option value="overwrite">覆盖本地</option>' +
                        '<option value="save_as_new">另存为新题（分配新 UID）</option>' +
                        '</select></div>';
                });
            }

            var modal = openModal("预览并合并题库包 (.zip)", html, [
                { label: "取消", onClick: closeModal },
                {
                    label: "确认合并",
                    cls: "ed-btn-primary",
                    onClick: function () {
                        closeModal();
                        var chain = Promise.resolve();
                        Object.keys(pkg.mediaMap).forEach(function (fn) {
                            var data = pkg.mediaMap[fn];
                            chain = chain.then(function () {
                                return store.saveMedia(fn, core.mimeForExt(fn), data).then(function (sres) {
                                    if (!sres || !sres.ok) {
                                        throw new Error("保存媒体失败：" + fn + " (" + ((sres && (sres.message || sres.error)) || "unknown") + ")");
                                    }
                                });
                            });
                        });
                        var added = 0, updated = 0, skipped = 0;
                        fresh.forEach(function (q) {
                            chain = chain.then(function () { return store.saveQuestion(q).then(function () { added++; }); });
                        });
                        conflicts.forEach(function (c) {
                            var act = resolutions[c.incoming.uid] || "keep";
                            if (act === "keep") { skipped++; return; }
                            var q = cloneQuestion(c.incoming);
                            if (act === "save_as_new") {
                                q.uid = core.generateUuidV4();
                                chain = chain.then(function () { return store.saveQuestion(q).then(function () { added++; }); });
                            } else {
                                chain = chain.then(function () { return store.saveQuestion(q).then(function () { updated++; }); });
                            }
                        });
                        chain.then(function () {
                            setToast("合并完成：新增 " + added + "，覆盖 " + updated + "，保留 " + skipped + "。", "success");
                            return refreshList(true).then(function () { onChange({ action: "import_zip", added: added, updated: updated }); });
                        }).catch(function (err) {
                            setToast("合并失败：" + (err && err.message || err), "error");
                        });
                    }
                }
            ], conflicts.length > 0, cleanupTempUrls);
            hydrateMediaElements(modal);

            modal.querySelectorAll("[data-res-uid]").forEach(function (sel) {
                sel.addEventListener("change", function () {
                    resolutions[sel.getAttribute("data-res-uid")] = sel.value;
                });
            });
            modal.querySelectorAll("[data-bulk]").forEach(function (btn) {
                btn.addEventListener("click", function () {
                    var v = btn.getAttribute("data-bulk");
                    modal.querySelectorAll("[data-res-uid]").forEach(function (sel) {
                        sel.value = v;
                        resolutions[sel.getAttribute("data-res-uid")] = v;
                    });
                });
            });
        }

        function openServerMergeModal(inspectData) {
            var pkgId = inspectData.package_id;
            var rep = inspectData.report || inspectData;
            var conflicts = Array.isArray(rep.conflicts) ? rep.conflicts : [];
            var canMerge = rep.can_merge !== false;
            var resolutions = {};
            conflicts.forEach(function (c) { resolutions[c.uid] = "keep"; });

            var html = '<p>预检完成：包内 <strong>' + esc(rep.question_count || 0) + '</strong> 题、新增 <strong>' +
                esc(rep.new_count || 0) + '</strong> 题、未变 <strong>' + esc(rep.unchanged_count || 0) + '</strong> 题、冲突 <strong>' +
                conflicts.length + '</strong> 题、引用媒体 <strong>' + esc(rep.referenced_media_count || rep.archive_media_count || 0) + '</strong> 个。</p>';
            if (!canMerge) {
                var diagParts = [];
                if (Array.isArray(rep.bad_media) && rep.bad_media.length) {
                    diagParts.push("损坏/伪造媒体：" + rep.bad_media.map(function (b) { return (b.entry || "") + "(" + (b.error || "") + ")"; }).join("、"));
                }
                if (Array.isArray(rep.missing_media) && rep.missing_media.length) {
                    diagParts.push("缺失媒体：" + rep.missing_media.join("、"));
                }
                if (Array.isArray(rep.invalid_questions) && rep.invalid_questions.length) {
                    diagParts.push("无效题目：" + rep.invalid_questions.map(function (q) { return "#" + (q.index + 1) + "(" + (q.error || "") + ")"; }).join("、"));
                }
                if (Array.isArray(rep.duplicate_uids) && rep.duplicate_uids.length) {
                    diagParts.push("重复 UID：" + rep.duplicate_uids.join("、"));
                }
                var diagHtml = diagParts.length ? ('<div class="small mt-1">' + esc(diagParts.join("；")) + '</div>') : '';
                html += '<div class="ed-banner is-danger">该题库包存在阻断性问题，无法合并，请先修复后重传。' + diagHtml + '</div>';
            }

            if (conflicts.length) {
                html += '<div style="margin-bottom:8px;display:flex;gap:6px;flex-wrap:wrap;">' +
                    '<button type="button" class="ed-btn ed-btn-sm" data-bulk="keep">全部保留本地</button>' +
                    '<button type="button" class="ed-btn ed-btn-sm" data-bulk="save_as_new">全部另存新题</button>' +
                    '<button type="button" class="ed-btn ed-btn-sm" data-bulk="overwrite">允许覆盖的全部覆盖</button></div>';
                conflicts.forEach(function (c) {
                    var local = c.local || {};
                    var incoming = c.incoming || {};
                    var blockOverwrite = c.overwrite_allowed === false || !!c.local_used;
                    var blockCode = c.overwrite_block_reason || (c.local_used ? "problem_in_use" : "");
                    var reason = blockCode === "problem_in_use"
                        ? "本地已用于比赛，禁止覆盖"
                        : (blockCode === "type_mismatch" ? "题型不一致，禁止覆盖" : (blockCode || ""));
                    var localMediaHtml = '';
                    if (local.image) localMediaHtml += '<div><img class="ed-option-thumb" data-media-src="' + esc(local.image) + '" data-lightbox="1" alt="本地图"></div>';
                    if (local.audio) localMediaHtml += '<audio controls preload="metadata" style="width:100%;height:30px;margin-top:4px;" data-media-src="' + esc(local.audio) + '"></audio>';
                    if (Array.isArray(local.option_images) && local.option_images.some(Boolean)) {
                        localMediaHtml += '<div class="ed-hint">选项含图：' + local.option_images.map(function (im, i) { return im ? String.fromCharCode(65 + i) : ""; }).filter(Boolean).join("/") + '</div>';
                    }
                    var incMediaHtml = '';
                    if (incoming.image) incMediaHtml += '<div class="ed-hint">含题干图：' + esc(incoming.image.slice(0, 12)) + '…</div>';
                    if (incoming.audio) incMediaHtml += '<div class="ed-hint">含题干音频：' + esc(incoming.audio.slice(0, 12)) + '…</div>';
                    if (Array.isArray(incoming.option_images) && incoming.option_images.some(Boolean)) {
                        incMediaHtml += '<div class="ed-hint">选项含图：' + incoming.option_images.map(function (im, i) { return im ? String.fromCharCode(65 + i) : ""; }).filter(Boolean).join("/") + '</div>';
                    }
                    html += '<div class="ed-conflict-card">' +
                        '<div class="ed-uid-line">UID：' + esc(c.uid) + (reason ? (' · <strong style="color:#DC2626;">' + esc(reason) + '</strong>') : '') + '</div>' +
                        '<div class="ed-conflict-compare">' +
                        '  <div class="ed-conflict-side"><h4>本地 #' + esc(c.local_id || local.id || "") + '（' + typeLabel(local.type) + '）</h4><div>' + esc(local.content || "（纯媒体）") + '</div>' +
                        '    <div class="ed-hint">答案：' + esc(local.answer || "") + (local.author ? (" · " + esc(local.author)) : "") + '</div>' +
                        localMediaHtml +
                        '  </div>' +
                        '  <div class="ed-conflict-side"><h4>导入包内（' + typeLabel(incoming.type) + '）</h4><div>' + esc(incoming.content || "（纯媒体）") + '</div>' +
                        '    <div class="ed-hint">答案：' + esc(incoming.answer || "") + (incoming.author ? (" · " + esc(incoming.author)) : "") + '</div>' +
                        incMediaHtml +
                        '  </div>' +
                        '</div>' +
                        '<select class="ed-select" data-res-uid="' + esc(c.uid) + '" data-block="' + (blockOverwrite ? "1" : "0") + '">' +
                        '<option value="keep">保留本地</option>' +
                        '<option value="overwrite"' + (blockOverwrite ? " disabled" : "") + '>覆盖本地</option>' +
                        '<option value="save_as_new">另存为新题</option>' +
                        '</select></div>';
                });
            }

            var pkgMerged = false;
            var merging = false;
            var abortIfUnmerged = function () {
                if (!pkgMerged && pkgId) {
                    pkgMerged = true;
                    store.abortPackage(pkgId).catch(function () {});
                }
            };
            var buttons = [
                {
                    label: "放弃导入",
                    onClick: function () {
                        closeModal();
                    }
                }
            ];
            if (canMerge) {
                buttons.push({
                    label: "执行合并",
                    cls: "ed-btn-primary",
                    onClick: function (modalEl) {
                        if (merging) return;
                        merging = true;
                        var btnList = modalEl ? modalEl.querySelectorAll(".ed-modal-footer button") : [];
                        btnList.forEach(function (b) { b.disabled = true; });
                        setToast("正在合并题库包...", "info");
                        store.mergePackage(pkgId, resolutions, state.author).then(function (r) {
                            merging = false;
                            if (!r.json || !r.json.ok) {
                                btnList.forEach(function (b) { b.disabled = false; });
                                setToast("合并失败：" + ((r.json && (r.json.message || r.json.error)) || ("HTTP " + r.status)), "error");
                                return;
                            }
                            pkgMerged = true;
                            closeModal();
                            var d = r.json.data || {};
                            setToast("合并成功：新增 " + (d.added_count || 0) + "，覆盖 " + (d.overwritten_count || 0) + "，另存 " + (d.saved_as_new_count || 0) + "，跳过 " + (d.skipped_count || 0) + "。", "success");
                            return refreshList(true).then(function () {
                                syncLegacyHasMediaFlag();
                                onChange({ action: "merge_package", data: d });
                            });
                        }).catch(function (err) {
                            merging = false;
                            btnList.forEach(function (b) { b.disabled = false; });
                            setToast("合并失败：" + (err && err.message || err), "error");
                        });
                    }
                });
            }

            var modal = openModal("服务端题库包预检与合并", html, buttons, conflicts.length > 0, abortIfUnmerged);
            hydrateMediaElements(modal);
            modal.querySelectorAll("[data-res-uid]").forEach(function (sel) {
                sel.addEventListener("change", function () {
                    resolutions[sel.getAttribute("data-res-uid")] = sel.value;
                });
            });
            modal.querySelectorAll("[data-bulk]").forEach(function (btn) {
                btn.addEventListener("click", function () {
                    var v = btn.getAttribute("data-bulk");
                    modal.querySelectorAll("[data-res-uid]").forEach(function (sel) {
                        if (v === "overwrite" && sel.getAttribute("data-block") === "1") return;
                        sel.value = v;
                        resolutions[sel.getAttribute("data-res-uid")] = v;
                    });
                });
            });
        }

        function openExportModal() {
            if (mode === "server") {
                var htmlS = '<p>导出为标准 <code>schema_version: 1</code> 题库包（不含 <code>used</code> 字段）。</p>' +
                    '<div class="ed-hint">可选：仅导出当前筛选条件匹配的题目，或导出全部题目。</div>';
                var triggerServerExport = function (exportFilters) {
                    closeModal();
                    if (typeof store.downloadExport !== "function") {
                        global.location.href = store.getExportUrl(exportFilters);
                        return;
                    }
                    setToast("正在生成导出题库包...", "info");
                    store.downloadExport(exportFilters).then(function (res) {
                        if (!res || !res.ok) {
                            setToast("导出失败：" + ((res && res.error) || "unknown"), "error");
                            return;
                        }
                        downloadBlob(res.blob, res.filename || "responder-bank.zip");
                        setToast("题库包已导出。", "success");
                    }).catch(function (err) {
                        setToast("导出失败：" + (err && err.message || err), "error");
                    });
                };
                openModal("导出题库包 (.zip)", htmlS, [
                    {
                        label: "仅导出当前筛选结果",
                        onClick: function () { triggerServerExport(state.filters); }
                    },
                    {
                        label: "导出全部题目",
                        cls: "ed-btn-primary",
                        onClick: function () { triggerServerExport({}); }
                    }
                ]);
                return;
            }

            var targetAll = state.allItems.slice();
            var targetFiltered = state.items.slice();
            var dupPairs = core.findDuplicatePairs(targetAll);
            var draftCount = targetAll.filter(function (q) { return q.status === "draft"; }).length;
            var html = '<p>导出前预检：共 <strong>' + targetAll.length + '</strong> 题（当前筛选 <strong>' + targetFiltered.length + '</strong> 题），草稿 <strong>' + draftCount + '</strong> 题，疑似重复 <strong>' + dupPairs.length + '</strong> 对。</p>' +
                (dupPairs.length ? ('<div class="ed-banner is-warn">检测到 ' + dupPairs.length + ' 对疑似重复题（同题型、相同题干与相同媒体），建议先排查再导出。</div>') : '') +
                '<label class="ed-field"><span class="ed-field-label">导出包备注（可选）</span><input class="ed-input" type="text" data-el="expNotes" placeholder="例如：2026 新生赛初稿"></label>';

            function doExport(list, isFullExport) {
                var notesEl = state.modalEl && state.modalEl.querySelector('[data-el="expNotes"]');
                var notes = notesEl ? notesEl.value.trim() : "";
                closeModal();
                if (!list.length) {
                    setToast("没有可导出的题目。", "warn");
                    return;
                }
                setToast("正在打包 ZIP...", "info");
                store.exportZip(list, { exporter: state.author, notes: notes, markClean: !!isFullExport }).then(function (res) {
                    if (!res.ok) {
                        setToast("导出失败：" + (res.message || res.error), "error");
                        return;
                    }
                    var ts = new Date().toISOString().replace(/[:T]/g, "-").slice(0, 19);
                    downloadBytes(res.zipBytes, "responder-bank-" + ts + ".zip", "application/zip");
                    if (isFullExport) state.dirty = false;
                    updateDirtyBadge();
                    setToast("已导出 " + res.questionCount + " 题、" + res.mediaCount + " 个媒体（" + fmtBytes(res.zipBytes.length) + "）。", "success");
                }).catch(function (err) {
                    setToast("导出失败：" + (err && err.message || err), "error");
                });
            }

            openModal("导出题库包 (.zip)", html, [
                { label: "导出当前筛选 (" + targetFiltered.length + " 题)", onClick: function () { doExport(targetFiltered, targetFiltered.length === targetAll.length); } },
                { label: "导出全部 (" + targetAll.length + " 题)", cls: "ed-btn-primary", onClick: function () { doExport(targetAll, true); } }
            ]);
        }

        function bindEvents() {
            var authorInput = el("authorInput");
            authorInput.value = state.author;
            authorInput.addEventListener("input", function () {
                state.author = truncateUtf8Bytes(authorInput.value.trim(), 64);
                setSavedAuthor(state.author);
            });

            el("pvAnswerToggle").addEventListener("change", function (ev) {
                state.showPreviewAnswer = !!ev.target.checked;
                renderPreview();
            });

            container.querySelectorAll("[data-filter]").forEach(function (ctrl) {
                var key = ctrl.getAttribute("data-filter");
                var evName = ctrl.tagName === "SELECT" ? "change" : "input";
                var timer = null;
                ctrl.addEventListener(evName, function () {
                    state.filters[key] = ctrl.value;
                    state.page = 1;
                    clearTimeout(timer);
                    timer = setTimeout(function () { refreshList(true); }, evName === "input" ? 180 : 0);
                });
            });

            el("txtFileInput").addEventListener("change", function (ev) {
                var f = ev.target.files && ev.target.files[0];
                ev.target.value = "";
                handleTxtImport(f);
            });
            el("zipFileInput").addEventListener("change", function (ev) {
                var f = ev.target.files && ev.target.files[0];
                ev.target.value = "";
                handleZipImport(f);
            });

            container.addEventListener("click", function (ev) {
                var pageBtn = ev.target.closest("[data-page]");
                if (pageBtn && !pageBtn.disabled) {
                    var targetPage = parseInt(pageBtn.getAttribute("data-page"), 10);
                    if (targetPage >= 1 && targetPage !== state.page) {
                        state.page = targetPage;
                        refreshList(true);
                    }
                    return;
                }
                var pasteZone = ev.target.closest("[data-paste-slot]");
                if (pasteZone) {
                    state.pasteTarget = pasteZone.getAttribute("data-paste-slot");
                    updatePasteTargetHighlights();
                }
                var selBtn = ev.target.closest("[data-select-key]");
                if (selBtn) {
                    var key = selBtn.getAttribute("data-select-key");
                    var found = state.items.find(function (it) { return itemKey(it) === key; });
                    if (found) selectItem(found);
                    return;
                }
                var actBtn = ev.target.closest("[data-action]");
                if (!actBtn) return;
                var action = actBtn.getAttribute("data-action");
                if (action === "dismiss-toast") setToast(null);
                else if (action === "new-q") createNewQuestion(parseInt(actBtn.getAttribute("data-type"), 10));
                else if (action === "dup-q") duplicateCurrent();
                else if (action === "del-q") deleteCurrentQuestion();
                else if (action === "save-q") saveCurrentQuestion();
                else if (action === "import-txt") el("txtFileInput").click();
                else if (action === "import-zip") el("zipFileInput").click();
                else if (action === "export-zip") openExportModal();
                else if (action === "clear-all" && mode === "offline") {
                    openModal("清空本地题库", '<p>确定清空浏览器 IndexedDB 中所有本地题目与媒体吗？请先导出 .zip 备份。</p>', [
                        { label: "取消", onClick: closeModal },
                        {
                            label: "确认清空",
                            cls: "ed-btn-danger",
                            onClick: function () {
                                closeModal();
                                store.clearAll().then(function () {
                                    stopClipPreview();
                                    revokeBlobUrls();
                                    state.originalItem = null;
                                    state.selectedKey = "";
                                    state.draft = null;
                                    state.dirty = false;
                                    state.draftDirty = false;
                                    return refreshList(true);
                                }).then(function () {
                                    renderEditor();
                                    renderPreview();
                                    setToast("已清空本地数据。", "success");
                                }).catch(function (err) {
                                    setToast("清空失败：" + (err && err.message || err), "error");
                                });
                            }
                        }
                    ]);
                } else if (action === "pick-media") {
                    var slot = actBtn.getAttribute("data-slot");
                    var fi = container.querySelector('[data-el="slotFileInput"]');
                    if (!fi) return;
                    fi.accept = slot === "stem-audio" ? "audio/*,.mp3,.wav,.ogg,.m4a" : "image/*,.png,.jpg,.jpeg,.webp,.gif";
                    fi.onchange = function () {
                        var f = fi.files && fi.files[0];
                        fi.value = "";
                        if (f) handleIncomingMediaFile(f, slot);
                    };
                    fi.click();
                } else if (action === "clear-media") {
                    assignMediaToSlot(actBtn.getAttribute("data-slot"), "");
                } else if (action === "test-clip") {
                    var aud = container.querySelector('[data-el="editorAudio"]');
                    if (!aud || !state.draft) return;
                    var start = Math.max(0, Number(state.draft.audio_start || 0));
                    var end = Math.max(0, Number(state.draft.audio_end || 0));
                    stopClipPreview();
                    state.clipAudio = aud;
                    var beginPlay = function () {
                        if (state.clipAudio !== aud) return;
                        try { aud.currentTime = start; } catch (e) {}
                        var started = false;
                        var p = aud.play();
                        if (p && typeof p.then === "function") {
                            p.then(function () { started = true; }).catch(function () {
                                stopClipPreview();
                                setToast("浏览器拦截了自动播放，请手动点击播放器。", "warn");
                            });
                        } else {
                            started = !aud.paused;
                        }
                        if (end > start) {
                            state.clipTimer = setInterval(function () {
                                if (state.clipAudio !== aud) {
                                    stopClipPreview();
                                    return;
                                }
                                if (aud.ended || (started && aud.paused) || aud.currentTime >= end) {
                                    stopClipPreview();
                                } else if (!aud.paused) {
                                    started = true;
                                }
                            }, 100);
                        }
                    };
                    if ((aud.readyState || 0) < 1 && start > 0 && typeof aud.addEventListener === "function") {
                        var metaFired = false;
                        aud.addEventListener("loadedmetadata", function () {
                            if (metaFired) return;
                            metaFired = true;
                            beginPlay();
                        });
                    } else {
                        beginPlay();
                    }
                }
            });

            // 聚焦目标槽位用于 Ctrl+V 粘贴图片
            container.addEventListener("focusin", function (ev) {
                var target = ev.target.closest("[data-paste-slot]");
                if (target) {
                    state.pasteTarget = target.getAttribute("data-paste-slot");
                    updatePasteTargetHighlights();
                }
            });

            // 编辑器表单输入联动实时预览
            container.addEventListener("input", function (ev) {
                if (!state.draft || isCurrentLocked()) return;
                var t = ev.target;
                if (t.hasAttribute("data-field")) {
                    var f = t.getAttribute("data-field");
                    if (f === "tags") {
                        state.draft.tags = t.value.split(/[,，]/).map(function (s) { return s.trim(); }).filter(Boolean);
                    } else if (f === "audio_start" || f === "audio_end") {
                        state.draft[f] = parseFloat(t.value) || 0;
                    } else if (f === "level" || f === "type") {
                        state.draft[f] = parseInt(t.value, 10);
                    } else {
                        state.draft[f] = t.value;
                    }
                    state.draftDirty = true;
                    updateDirtyBadge();
                    renderPreview();
                } else if (t.hasAttribute("data-opt-text")) {
                    var oi = parseInt(t.getAttribute("data-opt-text"), 10);
                    if (!Array.isArray(state.draft.options)) state.draft.options = ["", "", "", ""];
                    state.draft.options[oi] = t.value;
                    state.draftDirty = true;
                    updateDirtyBadge();
                    renderPreview();
                } else if (t.hasAttribute("data-info-text")) {
                    var ii = parseInt(t.getAttribute("data-info-text"), 10);
                    if (!Array.isArray(state.draft.info)) state.draft.info = ["", "", "", ""];
                    state.draft.info[ii] = t.value;
                    state.draftDirty = true;
                    updateDirtyBadge();
                    renderPreview();
                }
            });

            container.addEventListener("change", function (ev) {
                if (!state.draft || isCurrentLocked()) return;
                var t = ev.target;
                if (t.tagName === "SELECT" && t.hasAttribute("data-field")) {
                    var f = t.getAttribute("data-field");
                    if (f === "type") {
                        var nt = parseInt(t.value, 10);
                        state.draft.type = nt;
                        if (nt === 0) {
                            state.draft.options = state.draft.options || ["", "", "", ""];
                            state.draft.option_images = state.draft.option_images || ["", "", "", ""];
                            if (!/^[A-D]$/.test(String(state.draft.answer || "").toUpperCase())) state.draft.answer = "A";
                        } else if (nt === 2) {
                            state.draft.info = state.draft.info || ["", "", "", ""];
                        }
                        renderEditor();
                    } else if (f === "level") {
                        state.draft.level = parseInt(t.value, 10);
                    } else {
                        state.draft[f] = t.value;
                    }
                    state.draftDirty = true;
                    updateDirtyBadge();
                    renderPreview();
                }
            });

            // 拖拽媒体文件
            container.addEventListener("dragover", function (ev) {
                var dz = ev.target.closest("[data-drop-slot]");
                if (!dz) return;
                ev.preventDefault();
                dz.classList.add("is-dragover");
            });
            container.addEventListener("dragleave", function (ev) {
                var dz = ev.target.closest("[data-drop-slot]");
                if (dz && !dz.contains(ev.relatedTarget)) dz.classList.remove("is-dragover");
            });
            container.addEventListener("drop", function (ev) {
                var dz = ev.target.closest("[data-drop-slot]");
                if (!dz) return;
                ev.preventDefault();
                dz.classList.remove("is-dragover");
                var f = ev.dataTransfer && ev.dataTransfer.files && ev.dataTransfer.files[0];
                if (f) handleIncomingMediaFile(f, dz.getAttribute("data-drop-slot"));
            });

            // Ctrl+V 粘贴图片到当前聚焦槽位（选项或题干）；灯箱代理覆盖工作台与弹窗
            document.addEventListener("click", onDocLightboxClick);
            document.addEventListener("paste", onPaste);
            document.addEventListener("keydown", onKeydown);
            global.addEventListener("beforeunload", onBeforeUnload);
        }

        function onDocLightboxClick(ev) {
            var img = ev.target && typeof ev.target.closest === "function" ? ev.target.closest("[data-lightbox]") : null;
            if (!img || !img.src) return;
            if (container.contains(img) || (state.modalEl && state.modalEl.contains(img))) {
                openLightbox(img.src);
            }
        }

        function onPaste(ev) {
            if (!state.draft || isCurrentLocked()) return;
            if (state.modalEl || state.lightboxEl) return;
            if (!ev.target || !container.contains(ev.target)) return;
            var cd = ev.clipboardData;
            if (!cd || !cd.items) return;
            for (var i = 0; i < cd.items.length; i++) {
                var item = cd.items[i];
                if (item.kind === "file" && item.type && item.type.indexOf("image/") === 0) {
                    var file = item.getAsFile();
                    if (file) {
                        ev.preventDefault();
                        var slot = state.pasteTarget === "stem" ? "stem-image" : state.pasteTarget;
                        handleIncomingMediaFile(file, slot);
                        break;
                    }
                }
            }
        }

        function onKeydown(ev) {
            if (ev.key === "Escape") {
                if (state.lightboxEl) { closeLightbox(); return; }
                if (state.modalEl) { closeModal(); return; }
            }
        }

        function onBeforeUnload(ev) {
            if ((mode === "offline" && state.dirty) || state.draftDirty) {
                ev.preventDefault();
                ev.returnValue = "";
            }
        }

        buildShell();
        bindEvents();
        renderEditor();
        renderPreview();
        var ready = refreshList(false);

        return {
            ready: ready,
            refresh: refreshList,
            getAuthor: function () { return state.author; },
            getFilters: function () { return Object.assign({}, state.filters); },
            hasUnsavedDraft: function () { return !!state.draftDirty; },
            setToast: setToast,
            openExportModal: openExportModal,
            triggerZipImport: function () { el("zipFileInput").click(); },
            destroy: function () {
                document.removeEventListener("click", onDocLightboxClick);
                document.removeEventListener("paste", onPaste);
                document.removeEventListener("keydown", onKeydown);
                global.removeEventListener("beforeunload", onBeforeUnload);
                stopClipPreview();
                closeLightbox();
                closeModal();
                revokeBlobUrls();
            }
        };
    }

    var root = global.ResponderEditor = global.ResponderEditor || {};
    root.mount = mount;
})(typeof window !== "undefined" ? window : globalThis);
