/**
 * Responder 控制台前端脚本
 */
(function () {
  "use strict";

  const select = (el, all = false) => {
    el = el.trim();
    return all ? [...document.querySelectorAll(el)] : document.querySelector(el);
  };

  // 移动端导航折叠
  const mobileToggle = select(".mobile-nav-toggle");
  const navbar = select("#navbar");
  if (mobileToggle && navbar) {
    mobileToggle.addEventListener("click", function () {
      navbar.classList.toggle("navbar-mobile");
      const icon = mobileToggle.querySelector("i");
      if (icon) {
        icon.classList.toggle("bi-list");
        icon.classList.toggle("bi-x");
      }
    });
  }

  // 高亮当前导航项
  const path = window.location.pathname.replace(/\/+$/, "") || "/";
  select("#navbar .nav-link", true).forEach((link) => {
    const href = (link.getAttribute("href") || "").replace(/\/+$/, "");
    if (!href || href === "/logout" || href === "/logout_all") return;
    if (
      (href === "/main" &&
        (path === "/main" ||
          path === "/main/competition/detail" ||
          path === "/main/competition/edit")) ||
      (href !== "/main" && path.startsWith(href))
    ) {
      link.classList.add("active");
    }
  });

  // 全部下线二次确认
  select('form[action="/logout_all"]', true).forEach((form) => {
    form.addEventListener("submit", function (e) {
      if (form.dataset.confirmed === "1") return;
      e.preventDefault();
      if (typeof Swal !== "undefined") {
        Swal.fire({
          title: "强制全部下线",
          text: "确认强制注销所有在线设备？所有已登录页面都将退回登录页。",
          icon: "warning",
          showCancelButton: true,
          confirmButtonText: "全部下线",
          cancelButtonText: "取消",
          confirmButtonColor: "#dc3545",
        }).then((result) => {
          if (result.isConfirmed) {
            form.dataset.confirmed = "1";
            form.submit();
          }
        });
      } else if (window.confirm("确认强制注销所有在线设备？")) {
        form.dataset.confirmed = "1";
        form.submit();
      }
    });
  });

  // 主页损坏比赛记录强制清理
  select(".js-force-cleanup-corrupt", true).forEach((btn) => {
    btn.addEventListener("click", function () {
      const guid = btn.getAttribute("data-guid") || "";
      if (!guid) return;
      const runCleanup = () => {
        btn.disabled = true;
        fetch("/main/competition/delete", {
          method: "POST",
          headers: { "Content-Type": "application/x-www-form-urlencoded;charset=UTF-8" },
          body: new URLSearchParams({
            guid: guid,
            return_problems: "0",
            allow_corrupt: "1",
          }).toString(),
        })
          .then((res) => {
            if (res.status === 401) {
              window.location.href = "/start";
              return null;
            }
            return res.json().catch(() => ({ ok: false, message: "响应解析失败" }));
          })
          .then((data) => {
            if (!data) return;
            if (data.ok || data.code === 0) {
              window.location.reload();
            } else {
              btn.disabled = false;
              const msg = data.message || "清理失败";
              if (typeof Swal !== "undefined") Swal.fire({ title: "清理失败", text: msg, icon: "error" });
              else alert(msg);
            }
          })
          .catch(() => {
            btn.disabled = false;
            if (typeof Swal !== "undefined") Swal.fire({ title: "网络错误", text: "请求失败，请检查服务是否在线。", icon: "error" });
            else alert("请求失败，请检查服务是否在线。");
          });
      };
      if (typeof Swal !== "undefined") {
        Swal.fire({
          title: "强制清理损坏记录？",
          text: "将删除损坏比赛目录并从列表移除（不退回题目）。确认继续？",
          icon: "warning",
          showCancelButton: true,
          confirmButtonText: "强制清理",
          cancelButtonText: "取消",
          confirmButtonColor: "#dc3545",
        }).then((r) => {
          if (r.isConfirmed) runCleanup();
        });
      } else if (window.confirm("确认强制清理损坏比赛记录？")) {
        runCleanup();
      }
    });
  });
})();