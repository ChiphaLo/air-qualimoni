/* 在页面绘制前确定深浅色，避免闪一下 */
(function () {
  var t = null;
  try { t = localStorage.getItem('airmon-theme'); } catch (e) {}
  if (t !== 'light' && t !== 'dark') {
    t = window.matchMedia && matchMedia('(prefers-color-scheme: dark)').matches ? 'dark' : 'light';
  }
  document.documentElement.setAttribute('data-theme', t);
})();
