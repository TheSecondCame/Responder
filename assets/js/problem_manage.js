(function () {
    "use strict";

    function syncFileRequirement() {
        var action = document.querySelector('input[name="action"]:checked');
        var fileInput = document.getElementById('problemFile');
        if (!fileInput) return;
        var needFile = action && action.value !== 'dedup';
        fileInput.disabled = !needFile;
        fileInput.required = needFile;
    }

    var radios = document.querySelectorAll('input[name="action"]');
    for (var i = 0; i < radios.length; i++) {
        radios[i].addEventListener('change', syncFileRequirement);
    }
    syncFileRequirement();

    var restoreForm = document.getElementById('restoreBackupForm');
    if (restoreForm) {
        restoreForm.addEventListener('submit', function (e) {
            if (typeof Swal !== 'undefined' && typeof Swal.fire === 'function') {
                e.preventDefault();
                Swal.fire({
                    title: '确认从备份恢复题库？',
                    text: '将使用最新有效备份替换当前题库（如存在未结束或已抽题的比赛将被拦截）。',
                    icon: 'warning',
                    showCancelButton: true,
                    confirmButtonText: '确认恢复',
                    cancelButtonText: '取消'
                }).then(function (res) {
                    if (res && res.isConfirmed) {
                        restoreForm.submit();
                    }
                });
            }
        });
    }

    // ===== 挂载多媒体题库工作台（共享 editor_app.js + ServerApiStore） =====
    var editorHost = document.getElementById('problemEditorHost');
    var editorInstance = null;
    if (editorHost && window.ResponderEditor && typeof window.ResponderEditor.mount === 'function') {
        var apiStore = window.ResponderEditor.stores.createServerApiStore(window.ResponderEditor.core, '');
        editorInstance = window.ResponderEditor.mount({
            container: editorHost,
            store: apiStore,
            core: window.ResponderEditor.core,
            mode: 'server'
        });
    }

    // ===== 旧版 txt convert 覆盖多媒体题库强警告 =====
    var problemForm = document.getElementById('problemForm');
    if (problemForm) {
        problemForm.addEventListener('submit', function (e) {
            var action = document.querySelector('input[name="action"]:checked');
            var hasMedia = problemForm.getAttribute('data-has-media') === '1';
            if (action && action.value === 'convert' && hasMedia) {
                var warnMsg = '当前题库包含图片或音频题目！使用旧版 .txt 执行「转换题库」会完整替换整库并丢失所有多媒体引用。若要保留多媒体，请优先使用上方「导入 .zip」。确定继续覆盖？';
                if (typeof Swal !== 'undefined' && typeof Swal.fire === 'function') {
                    e.preventDefault();
                    Swal.fire({
                        title: '警告：将覆盖含多媒体题库',
                        text: warnMsg,
                        icon: 'warning',
                        showCancelButton: true,
                        confirmButtonText: '仍要覆盖转换',
                        cancelButtonText: '取消',
                        confirmButtonColor: '#dc3545'
                    }).then(function (res) {
                        if (res && res.isConfirmed) problemForm.submit();
                    });
                } else if (!window.confirm(warnMsg)) {
                    e.preventDefault();
                }
            }
        });
    }

    // ===== 孤立媒体文件 GC（预览 -> 确认执行） =====
    var btnPreviewGc = document.getElementById('btnPreviewMediaGc');
    var btnRunGc = document.getElementById('btnRunMediaGc');
    var gcStatus = document.getElementById('mediaGcStatus');
    function fmtGcBytes(n) {
        var b = Number(n || 0);
        if (b < 1024) return b + ' B';
        if (b < 1024 * 1024) return (b / 1024).toFixed(1) + ' KB';
        return (b / (1024 * 1024)).toFixed(2) + ' MB';
    }
    function parseRespSafe(res) {
        if (res.status === 401) {
            window.location.href = '/start';
            return Promise.resolve({ ok: false, status: 401, error: 'unauthorized', redirected: true });
        }
        return res.text().then(function (txt) {
            var parsed = null;
            try { parsed = txt ? JSON.parse(txt) : null; } catch (e) { parsed = null; }
            if (!parsed || typeof parsed !== 'object') {
                return { ok: false, status: res.status, error: 'HTTP ' + res.status };
            }
            if (res.status === 403 && parsed.error === 'csrf_forbidden') {
                parsed.error = '跨站请求被拒绝（403），请刷新页面后重试';
            }
            return parsed;
        });
    }

    function truncateUtf8Bytes(str, maxBytes) {
        var s = String(str || '');
        if (typeof TextEncoder !== 'undefined') {
            var enc = new TextEncoder();
            if (enc.encode(s).length <= maxBytes) return s;
            var out = '';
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
        var acc = '';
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

    if (btnPreviewGc && gcStatus) {
        btnPreviewGc.addEventListener('click', function () {
            btnPreviewGc.disabled = true;
            if (btnRunGc) btnRunGc.classList.add('d-none');
            gcStatus.classList.remove('d-none', 'text-danger', 'text-success');
            gcStatus.classList.add('text-secondary');
            gcStatus.textContent = '正在扫描题库、全部历史备份与比赛快照…';
            fetch('/main/problems/media/gc', { cache: 'no-store' })
                .then(parseRespSafe)
                .then(function (payload) {
                    if (payload && payload.redirected) return;
                    btnPreviewGc.disabled = false;
                    if (!payload || !payload.ok) {
                        gcStatus.classList.remove('text-success');
                        gcStatus.classList.add('text-danger');
                        gcStatus.textContent = '扫描失败：' + ((payload && payload.error) || '未知错误');
                        return;
                    }
                    var d = payload.data || {};
                    var candCount = (d.candidates || []).length;
                    var warnText = (d.warnings && d.warnings.length) ? ('；告警：' + d.warnings.join(' / ')) : '';
                    gcStatus.textContent = '扫描 ' + (d.scanned_files || 0) + ' 个媒体文件：引用中 ' + (d.referenced_count || 0)
                        + ' 个，1 小时保护跳过 ' + (d.skipped_recent_count || 0)
                        + ' 个，可清理孤立文件 ' + candCount + ' 个（' + fmtGcBytes(d.reclaimable_bytes || 0) + '）' + warnText + '。';
                    if (btnRunGc && candCount > 0 && !(d.warnings && d.warnings.length)) {
                        btnRunGc.classList.remove('d-none');
                        btnRunGc.setAttribute('data-count', String(candCount));
                        btnRunGc.setAttribute('data-bytes', fmtGcBytes(d.reclaimable_bytes || 0));
                    }
                })
                .catch(function () {
                    btnPreviewGc.disabled = false;
                    gcStatus.classList.add('text-danger');
                    gcStatus.textContent = '扫描请求失败，请检查服务是否在线。';
                });
        });
    }
    if (btnRunGc && gcStatus) {
        btnRunGc.addEventListener('click', function () {
            var cnt = btnRunGc.getAttribute('data-count') || '0';
            var bstr = btnRunGc.getAttribute('data-bytes') || '0 B';
            var msg = '确定删除 ' + cnt + ' 个孤立媒体文件（共 ' + bstr + '）吗？已确认这些文件未被当前题库、全部历史备份和任何比赛引用，且超过 1 小时未修改。';
            var execGc = function () {
                btnRunGc.disabled = true;
                fetch('/main/problems/media/gc', {
                    method: 'POST',
                    headers: { 'Content-Type': 'application/json' },
                    body: JSON.stringify({ confirmed: true })
                })
                    .then(parseRespSafe)
                    .then(function (payload) {
                        if (payload && payload.redirected) return;
                        btnRunGc.disabled = false;
                        if (!payload || !payload.ok) {
                            gcStatus.classList.remove('text-success');
                            gcStatus.classList.add('text-danger');
                            gcStatus.textContent = '清理失败：' + ((payload && payload.error) || '未知错误');
                            return;
                        }
                        var d = payload.data || {};
                        btnRunGc.classList.add('d-none');
                        gcStatus.classList.remove('text-secondary', 'text-danger');
                        gcStatus.classList.add('text-success');
                        gcStatus.textContent = '清理完成：已删除 ' + (d.deleted_count || 0) + ' 个孤立媒体文件，释放 ' + fmtGcBytes(d.reclaimed_bytes || 0) + '。';
                    })
                    .catch(function () {
                        btnRunGc.disabled = false;
                        gcStatus.classList.add('text-danger');
                        gcStatus.textContent = '清理请求异常。';
                    });
            };
            if (typeof Swal !== 'undefined' && typeof Swal.fire === 'function') {
                Swal.fire({
                    title: '确认清理孤立媒体文件？',
                    text: msg,
                    icon: 'warning',
                    showCancelButton: true,
                    confirmButtonText: '确认删除',
                    cancelButtonText: '取消',
                    confirmButtonColor: '#dc3545'
                }).then(function (r) { if (r && r.isConfirmed) execGc(); });
            } else if (window.confirm(msg)) {
                execGc();
            }
        });
    }

    // ===== AI 重复考点审查（仅当后端启用 AI 配置并渲染 #aiReviewSection 时激活） =====
    var aiSection = document.getElementById('aiReviewSection');
    if (!aiSection) return;

    var btnStart = document.getElementById('btnStartAiReview');
    var btnCancel = document.getElementById('btnCancelAiReview');
    var btnLoadLast = document.getElementById('btnLoadLastReview');
    var progressWrap = document.getElementById('aiReviewProgressWrap');
    var progressText = document.getElementById('aiReviewProgressText');
    var progressMeta = document.getElementById('aiReviewProgressMeta');
    var progressBar = document.getElementById('aiReviewProgressBar');
    var errorAlert = document.getElementById('aiReviewErrorAlert');
    var summaryBox = document.getElementById('aiReviewSummary');
    var resultsBox = document.getElementById('aiReviewResults');
    var deleteBar = document.getElementById('aiReviewDeleteBar');
    var selectedCountEl = document.getElementById('aiSelectedCount');
    var btnDelete = document.getElementById('btnDeleteSelectedDuplicates');

    var pollTimer = null;
    var activeJobId = null;

    function esc(s) {
        return String(s == null ? '' : s)
            .replace(/&/g, '&amp;')
            .replace(/</g, '&lt;')
            .replace(/>/g, '&gt;')
            .replace(/"/g, '&quot;')
            .replace(/'/g, '&#39;');
    }

    function formatApiError(codeOrMsg, payload) {
        var code = String(codeOrMsg || '');
        var data = (payload && payload.data) || {};
        if (code === 'ai_review_disabled') return 'AI 审查功能当前未启用（data/ai.json 中 enabled 未设为 true）。';
        if (code === 'bank_corrupted') return '当前题库处于完整性异常状态（维护模式），请先从备份恢复或重新转换题库。';
        if (code === 'review_in_progress') {
            if (data.active_owner === 'desktop') return '桌面端正在执行 AI 审查，请等待桌面端完成后再操作。';
            return 'AI 审查正在进行中，请等待完成或先取消当前审查。';
        }
        if (code === 'review_owned_by_desktop') return '当前审查由桌面端发起，请在桌面端窗口停止或等待完成。';
        if (code === 'job_not_found') return '未找到对应的审查任务，可能服务已重启，请尝试「加载上次报告」。';
        if (code === 'missing_item_hash') return '删除请求缺少题目内容摘要校验值，请重新加载报告。';
        if (code === 'report_required') return '未找到可用的审查报告，请先执行审查。';
        if (code === 'item_not_in_report') return '部分目标题目不在当前审查报告内或报告已过期，请重新审查后再试。';
        if (code === 'failed_to_start_review') return '无法启动后台 AI 审查线程，请稍后重试。';
        if (code === 'csrf_forbidden') return '跨站或来源校验失败，请刷新当前页面后重试。';
        return code || '请求处理失败';
    }

    function showError(msg) {
        if (!errorAlert) return;
        if (!msg) {
            errorAlert.classList.add('d-none');
            errorAlert.textContent = '';
            return;
        }
        errorAlert.classList.remove('d-none');
        errorAlert.innerHTML = '<i class="bi bi-exclamation-triangle-fill me-1"></i> ' + esc(msg);
    }

    function finishProgressBar(ok, hide) {
        if (!progressBar) return;
        progressBar.classList.remove('progress-bar-animated', 'progress-bar-striped', 'bg-danger', 'bg-success');
        if (hide && progressWrap) {
            progressWrap.classList.add('d-none');
            return;
        }
        if (ok) {
            progressBar.classList.add('bg-success');
            progressBar.style.width = '100%';
        } else {
            progressBar.classList.add('bg-danger');
        }
    }

    function setControlsBusy(busy, showCancelBtn) {
        if (btnStart) btnStart.disabled = busy;
        if (btnLoadLast) btnLoadLast.disabled = busy;
        if (btnCancel) {
            if (busy && showCancelBtn) {
                btnCancel.classList.remove('d-none');
                btnCancel.disabled = false;
            } else {
                btnCancel.classList.add('d-none');
                btnCancel.disabled = false;
            }
        }
        if (btnDelete) {
            if (busy) {
                btnDelete.disabled = true;
            } else {
                updateSelectedCount();
            }
        }
    }

    function collectUniqueCheckedItems() {
        var checks = resultsBox ? resultsBox.querySelectorAll('.js-dup-check:checked') : [];
        var seen = Object.create(null);
        var items = [];
        for (var i = 0; i < checks.length; i++) {
            var t = Number(checks[i].getAttribute('data-type'));
            var id = Number(checks[i].getAttribute('data-id'));
            var h = checks[i].getAttribute('data-hash') || '';
            var key = t + ':' + id;
            if (seen[key]) continue;
            seen[key] = true;
            items.push({ type: t, id: id, hash: h });
        }
        return items;
    }

    function updateProgressUI(data) {
        if (!progressWrap) return;
        progressWrap.classList.remove('d-none');
        var total = Number(data.total || 0);
        var proc = Number(data.processed || 0);
        var pct = total > 0 ? Math.min(100, Math.round((proc * 100) / total)) : (data.status === 'completed' ? 100 : 15);
        if (progressBar) {
            if (data.status === 'running') {
                progressBar.classList.remove('bg-danger', 'bg-success');
                progressBar.classList.add('progress-bar-striped', 'progress-bar-animated');
            }
            progressBar.style.width = pct + '%';
        }
        if (progressText) progressText.textContent = data.message || '正在审查…';
        if (progressMeta) {
            progressMeta.textContent = '缓存命中 ' + (data.cached_hits || 0)
                + ' · 本次分析 ' + (data.newly_analyzed || 0)
                + ' · 失败批次 ' + (data.failed_batches || 0);
        }
    }

    function updateSelectedCount() {
        var count = collectUniqueCheckedItems().length;
        if (selectedCountEl) selectedCountEl.textContent = String(count);
        if (btnDelete) btnDelete.disabled = (count === 0);
    }

    function renderSummary(report) {
        if (!summaryBox) return;
        summaryBox.classList.remove('d-none');
        var cards = [
            { label: '扫描总题数', val: report.scanned || 0, cls: 'text-dark' },
            { label: '缓存命中', val: report.skipped_cached || 0, cls: 'text-success' },
            { label: '本次 AI 分析', val: report.newly_analyzed || 0, cls: 'text-primary' },
            { label: '失败批次', val: report.failed_batches || 0, cls: (report.failed_batches > 0 ? 'text-danger' : 'text-secondary') },
            { label: '本地预筛组', val: report.local_candidates || 0, cls: 'text-info' },
            { label: '告警分组总数', val: (report.groups || []).length, cls: ((report.groups || []).length > 0 ? 'text-danger' : 'text-success') }
        ];
        summaryBox.innerHTML = cards.map(function (c) {
            return '<div class="col-6 col-md-4 col-lg-2"><div class="p-2 border rounded bg-light text-center">'
                + '<div class="small text-secondary">' + esc(c.label) + '</div>'
                + '<div class="fs-5 fw-bold tabular-nums ' + c.cls + '">' + esc(c.val) + '</div>'
                + '</div></div>';
        }).join('');
    }

    function sourceBadge(src) {
        if (src === 'local+ai') return '<span class="badge text-bg-primary">本地 + AI</span>';
        if (src === 'local') return '<span class="badge text-bg-secondary">本地预筛</span>';
        return '<span class="badge text-bg-info">AI 语义</span>';
    }

    function severityBadge(sev) {
        if (sev === 'high') return '<span class="badge text-bg-danger">高风险</span>';
        if (sev === 'low') return '<span class="badge text-bg-secondary">低风险</span>';
        return '<span class="badge text-bg-warning">中风险</span>';
    }

    function renderReport(report) {
        if (!report) return;
        renderSummary(report);
        if (report.cancelled) {
            showError('审查已由管理员中止：' + (report.ai_error || '审查已取消。'));
        } else if (!report.ok) {
            showError('AI 审查失败：' + (report.ai_error || '未返回有效模型分析结果。')
                + (report.local_candidates > 0 ? '（仅保留本地确定性预筛结果）' : ''));
        } else if (report.ai_error) {
            showError('部分批次调用异常：' + report.ai_error + (report.local_candidates > 0 ? '（已保留本地确定性预筛及已成功批次结果）' : ''));
        } else if (report.untagged_count > 0) {
            showError('注意：有 ' + report.untagged_count + ' 道题未能获取有效的 AI 考点标签（可能部分批次返回格式异常）。');
        } else {
            showError('');
        }

        var groups = report.groups || [];
        if (!resultsBox) return;
        var staleBanner = report.stale_bank
            ? '<div class="alert alert-warning mb-3"><i class="bi bi-exclamation-circle me-1"></i> 题库在本次报告生成后已发生变更，建议点击「开始 AI 审查」获取最新状态；已变更条目已锁定禁止删除。</div>'
            : '';
        if (groups.length === 0) {
            if (report.cancelled) {
                resultsBox.innerHTML = staleBanner + '<div class="alert alert-warning mb-0"><i class="bi bi-stop-circle me-1"></i> 本次审查已取消，未生成完整重复报告。</div>';
            } else if (!report.ok) {
                resultsBox.innerHTML = staleBanner + '<div class="alert alert-danger mb-0"><i class="bi bi-x-octagon me-1"></i> 本次审查未能完成 AI 分析（未排查语义重复），请检查 AI 接口配置与网络后重试。</div>';
            } else {
                resultsBox.innerHTML = staleBanner + '<div class="alert alert-success mb-0"><i class="bi bi-check-circle me-1"></i> 未发现疑似重复考点的题目分组。</div>';
            }
            if (deleteBar) deleteBar.classList.add('d-none');
            return;
        }

        var html = staleBanner;
        for (var gi = 0; gi < groups.length; gi++) {
            var g = groups[gi];
            var confPct = Math.round(Number(g.confidence || 0) * 100);
            html += '<div class="border rounded mb-3 overflow-hidden">';
            html += '<div class="p-2 px-3 bg-light border-bottom d-flex flex-wrap align-items-center justify-content-between gap-2">';
            html += '<div class="d-flex flex-wrap align-items-center gap-2">'
                + severityBadge(g.severity)
                + sourceBadge(g.source)
                + '<strong>考点：' + esc(g.knowledge_point) + '</strong>'
                + '<span class="badge text-bg-light border">置信度 ' + confPct + '%</span>'
                + '</div>';
            html += '<div class="small text-secondary">组内 ' + (g.items ? g.items.length : 0) + ' 题</div>';
            html += '</div>';

            if (g.reason) {
                html += '<div class="px-3 py-2 small text-secondary bg-white border-bottom"><strong>判定理由：</strong>' + esc(g.reason) + '</div>';
            }

            html += '<div class="table-responsive"><table class="table table-sm table-hover align-middle mb-0">';
            html += '<thead><tr><th style="width:42px;">选删</th><th style="width:76px;">题型</th><th style="width:68px;">题号</th><th style="width:88px;">状态</th><th>题干与答案</th><th style="width:72px;">置信度</th></tr></thead><tbody>';
            var items = g.items || [];
            for (var ii = 0; ii < items.length; ii++) {
                var it = items[ii];
                var itemPct = Math.round(Number(it.confidence || g.confidence || 0) * 100);
                var statusBadge = it.stale
                    ? '<span class="badge text-bg-secondary">已变更，跳过</span>'
                    : (it.used ? '<span class="badge text-bg-warning">已用</span>' : '<span class="badge text-bg-success">未用</span>');
                var extrasHtml = '';
                if (it.extras && it.extras.length > 0) {
                    extrasHtml = '<div class="small text-muted mt-1">'
                        + it.extras.map(function (ex, idx) {
                            var prefix = (it.type === 0) ? (String.fromCharCode(65 + idx) + '. ') : ((idx + 1) + '. ');
                            return esc(prefix + ex);
                        }).join(' ｜ ')
                        + '</div>';
                }
                var mediaHtml = '';
                if (it.image) {
                    mediaHtml += '<img src="/main/problems/media/' + encodeURIComponent(it.image) + '" alt="题干图" style="max-height:64px;max-width:120px;object-fit:contain;border:1px solid #e2e8f0;border-radius:4px;margin-right:6px;">';
                }
                if (Array.isArray(it.option_images)) {
                    it.option_images.forEach(function (oi, oidx) {
                        if (oi) {
                            mediaHtml += '<span class="badge text-bg-light border me-1">' + String.fromCharCode(65 + oidx) + '图</span>'
                                + '<img src="/main/problems/media/' + encodeURIComponent(oi) + '" alt="选项图" style="max-height:42px;max-width:80px;object-fit:contain;border:1px solid #e2e8f0;border-radius:4px;margin-right:6px;">';
                        }
                    });
                }
                if (it.audio) {
                    var aFrag = '';
                    var aStart = Number(it.audio_start || 0);
                    var aEnd = Number(it.audio_end || 0);
                    if (isFinite(aStart) && isFinite(aEnd) && (aStart > 0 || aEnd > aStart)) {
                        aFrag = '#t=' + Math.max(0, aStart) + (aEnd > aStart ? (',' + aEnd) : '');
                    }
                    mediaHtml += '<div class="mt-1"><audio controls preload="metadata" style="height:30px;max-width:260px;" src="/main/problems/media/' + encodeURIComponent(it.audio) + aFrag + '"></audio></div>';
                }
                if (mediaHtml) {
                    mediaHtml = '<div class="mt-1 d-flex flex-wrap align-items-center gap-1">' + mediaHtml + '</div>';
                }
                var stemLabel = String(it.content || '').trim() || (it.audio ? '（纯音频题干）' : (it.image ? '（纯图片题干）' : ''));
                html += '<tr class="' + (it.stale ? 'table-secondary' : '') + '">';
                html += '<td><input class="form-check-input js-dup-check" type="checkbox"'
                    + ' data-type="' + esc(it.type) + '"'
                    + ' data-id="' + esc(it.id) + '"'
                    + ' data-hash="' + esc(it.hash || '') + '"'
                    + (it.stale ? ' disabled' : '') + '></td>';
                html += '<td>' + esc(it.type_name) + '</td>';
                html += '<td class="tabular-nums">#' + esc(it.id) + '</td>';
                html += '<td>' + statusBadge + '</td>';
                html += '<td><div class="fw-semibold">' + esc(stemLabel) + '</div>'
                    + mediaHtml
                    + '<div class="small text-primary mt-1">答案：' + esc(it.answer) + '</div>'
                    + extrasHtml + '</td>';
                html += '<td class="tabular-nums">' + itemPct + '%</td>';
                html += '</tr>';
            }
            html += '</tbody></table></div></div>';
        }
        resultsBox.innerHTML = html;
        if (deleteBar) deleteBar.classList.remove('d-none');
        updateSelectedCount();
    }

    if (resultsBox) {
        resultsBox.addEventListener('change', function (e) {
            if (e.target && e.target.classList.contains('js-dup-check')) {
                updateSelectedCount();
            }
        });
    }

    function stopPolling() {
        if (pollTimer) {
            clearInterval(pollTimer);
            pollTimer = null;
        }
    }

    function pollStatus(jobId, latestFlag) {
        var qs = [];
        if (jobId) qs.push('job_id=' + encodeURIComponent(jobId));
        if (latestFlag) qs.push('latest=1');
        var url = '/main/problems/review' + (qs.length ? ('?' + qs.join('&')) : '');

        return fetch(url, { cache: 'no-store' })
            .then(function (res) {
                if (res.status === 401) {
                    stopPolling();
                    window.location.href = '/start';
                    return null;
                }
                return res.json().catch(function () { return { ok: false, error: '响应解析失败' }; });
            })
            .then(function (payload) {
                if (!payload) return;
                if (!payload.ok) {
                    stopPolling();
                    setControlsBusy(false, false);
                    finishProgressBar(false, false);
                    showError(formatApiError(payload.error, payload) || '查询审查状态失败');
                    return;
                }
                var data = payload.data || {};
                if (data.status === 'running') {
                    setControlsBusy(true, true);
                    updateProgressUI(data);
                    if (!pollTimer && data.job_id) {
                        activeJobId = data.job_id;
                        pollTimer = setInterval(function () { pollStatus(activeJobId, false); }, 1200);
                    }
                } else if (data.status === 'completed' || data.status === 'failed') {
                    stopPolling();
                    setControlsBusy(false, false);
                    updateProgressUI(data);
                    finishProgressBar(data.status === 'completed', false);
                    if (data.report) {
                        renderReport(data.report);
                    } else if (data.error) {
                        showError(data.error);
                    }
                } else {
                    stopPolling();
                    setControlsBusy(false, false);
                    finishProgressBar(true, true);
                    if (data.process_busy && data.active_owner === 'desktop') {
                        showError('桌面端正在执行 AI 审查，请等待桌面端完成后再操作。');
                    }
                    if (latestFlag && !data.report && resultsBox) {
                        resultsBox.innerHTML = '<div class="alert alert-secondary mb-0"><i class="bi bi-info-circle me-1"></i> 暂无历史审查报告，请点击「开始 AI 审查」生成报告。</div>';
                        if (deleteBar) deleteBar.classList.add('d-none');
                    }
                }
            })
            .catch(function () {
                stopPolling();
                setControlsBusy(false, false);
                finishProgressBar(false, false);
                showError('轮询审查进度失败，请检查服务是否在线。');
            });
    }

    function startReviewRequest() {
        showError('');
        setControlsBusy(true, true);
        if (resultsBox) resultsBox.innerHTML = '';
        if (summaryBox) summaryBox.classList.add('d-none');
        if (deleteBar) deleteBar.classList.add('d-none');
        if (progressWrap) progressWrap.classList.remove('d-none');
        if (progressBar) {
            progressBar.classList.remove('bg-danger', 'bg-success');
            progressBar.classList.add('progress-bar-striped', 'progress-bar-animated');
            progressBar.style.width = '10%';
        }
        if (progressText) progressText.textContent = '正在启动 AI 审查任务…';

        fetch('/main/problems/review', {
            method: 'POST',
            headers: { 'Content-Type': 'application/x-www-form-urlencoded;charset=UTF-8' },
            body: 'confirmed=1'
        })
            .then(function (res) {
                if (res.status === 401) {
                    stopPolling();
                    window.location.href = '/start';
                    return null;
                }
                return res.json().catch(function () { return { ok: false, error: '响应解析失败' }; });
            })
            .then(function (payload) {
                if (!payload) return;
                if (!payload.ok) {
                    setControlsBusy(false, false);
                    finishProgressBar(false, false);
                    if (progressText) progressText.textContent = '未能启动 AI 审查';
                    showError(formatApiError(payload.error, payload) || '启动 AI 审查失败');
                    return;
                }
                var data = payload.data || {};
                activeJobId = data.job_id || null;
                stopPolling();
                pollStatus(activeJobId, false);
                pollTimer = setInterval(function () { pollStatus(activeJobId, false); }, 1200);
            })
            .catch(function () {
                setControlsBusy(false, false);
                finishProgressBar(false, false);
                if (progressText) progressText.textContent = '启动请求异常';
                showError('网络错误，无法启动 AI 审查。');
            });
    }

    if (btnCancel) {
        btnCancel.addEventListener('click', function () {
            btnCancel.disabled = true;
            if (progressText) progressText.textContent = '正在请求取消审查，等待当前接口调用收敛…';
            fetch('/main/problems/review/cancel', {
                method: 'POST',
                headers: { 'Content-Type': 'application/x-www-form-urlencoded;charset=UTF-8' },
                body: 'cancel=1'
            })
                .then(function (res) {
                    if (res.status === 401) {
                        window.location.href = '/start';
                        return null;
                    }
                    return res.json().catch(function () { return null; });
                })
                .then(function (payload) {
                    if (payload && !payload.ok) {
                        btnCancel.disabled = false;
                        showError(formatApiError(payload.error, payload));
                    }
                })
                .catch(function () {
                    btnCancel.disabled = false;
                });
        });
    }

    if (btnStart) {
        btnStart.addEventListener('click', function () {
            var model = aiSection.getAttribute('data-model') || '';
            var endpoint = aiSection.getAttribute('data-endpoint') || '';
            var sendContent = aiSection.getAttribute('data-send-content') === '1';
            var scopeText = sendContent
                ? '完整题目内容（将发送题干、答案、选项/线索与难度至外部 AI）'
                : '脱敏模式（将发送题干与答案至外部 AI，不含选项/线索等元数据）';
            var msg = '模型：' + model + '\n接口：' + endpoint + '\n发送范围：' + scopeText
                + '\n\n内容未变的题目将直接命中本地缓存。本操作只生成重复告警，不会自动删除或修改任何题目内容。确认开始审查？';

            if (typeof Swal !== 'undefined' && typeof Swal.fire === 'function') {
                Swal.fire({
                    title: '确认开始 AI 重复考点审查？',
                    text: msg,
                    icon: 'info',
                    showCancelButton: true,
                    confirmButtonText: '开始审查',
                    cancelButtonText: '取消'
                }).then(function (r) {
                    if (r && r.isConfirmed) startReviewRequest();
                });
            } else if (window.confirm(msg)) {
                startReviewRequest();
            }
        });
    }

    if (btnLoadLast) {
        btnLoadLast.addEventListener('click', function () {
            showError('');
            pollStatus(null, true);
        });
    }

    if (btnDelete) {
        btnDelete.addEventListener('click', function () {
            var items = collectUniqueCheckedItems();
            if (!items.length) return;

            var executeDelete = function () {
                setControlsBusy(true, false);
                fetch('/main/problems/review/delete', {
                    method: 'POST',
                    headers: { 'Content-Type': 'application/x-www-form-urlencoded;charset=UTF-8' },
                    body: new URLSearchParams({ items: JSON.stringify(items) }).toString()
                })
                    .then(function (res) {
                        if (res.status === 401) {
                            window.location.href = '/start';
                            return null;
                        }
                        return res.json().catch(function () { return { ok: false, error: '响应解析失败' }; });
                    })
                    .then(function (payload) {
                        setControlsBusy(false, false);
                        if (!payload) return;
                        if (!payload.ok) {
                            var errMsg = formatApiError(payload.error, payload) || '删除题目失败';
                            showError(errMsg);
                            if (typeof Swal !== 'undefined') {
                                Swal.fire({ title: '操作未完成', text: errMsg, icon: 'warning' });
                            }
                            return;
                        }
                        var summary = (payload.data && payload.data.summary) || '已删除勾选题目。';
                        var doReload = function () {
                            if (editorInstance && typeof editorInstance.hasUnsavedDraft === 'function' && editorInstance.hasUnsavedDraft()) {
                                if (!window.confirm('题库工作台存在未保存草稿，刷新页面将丢失当前编辑内容。确认刷新？')) return;
                            }
                            window.location.reload();
                        };
                        if (typeof Swal !== 'undefined') {
                            Swal.fire({
                                title: '删除成功',
                                text: summary,
                                icon: 'success',
                                confirmButtonText: '刷新题库视图'
                            }).then(doReload);
                        } else {
                            alert(summary);
                            doReload();
                        }
                    })
                    .catch(function () {
                        setControlsBusy(false, false);
                        showError('网络错误，删除请求未能完成。');
                    });
            };

            var confirmText = '确定删除勾选的 ' + items.length + ' 道不重复题目？删除前将自动备份至 data/problems_backup/，重排剩余题号并在 server.log 记录完整审计日志。';
            if (typeof Swal !== 'undefined' && typeof Swal.fire === 'function') {
                Swal.fire({
                    title: '确认删除勾选的重复题？',
                    text: confirmText,
                    icon: 'warning',
                    showCancelButton: true,
                    confirmButtonText: '确认删除',
                    cancelButtonText: '取消',
                    confirmButtonColor: '#dc3545'
                }).then(function (r) {
                    if (r && r.isConfirmed) executeDelete();
                });
            } else if (window.confirm(confirmText)) {
                executeDelete();
            }
        });
    }

    // 页面载入时自动检查是否有正在运行或已完成的任务
    pollStatus(null, false);
})();
