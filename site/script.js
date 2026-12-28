// Small touches only: the page reads and downloads the same without any of this.
(function () {
  "use strict";
  var calm = matchMedia("(prefers-reduced-motion: reduce)");

  // ----- The name flinches when it loads and when it is touched -----
  // The same idea as the plugin's Modern style: a random hit that overshoots and settles like a
  // spring. This is a drawing of it in CSS, not the plugin's render.
  var mark = document.querySelector("[data-flinch]"), jolting = false;
  function jolt(power) {
    if (jolting || calm.matches) return;
    jolting = true;
    mark.classList.add("jolting");
    var start = null, side = Math.random() < 0.5 ? -1 : 1, bands = [0, 0, 0].map(function () { return (Math.random() - 0.5) * 0.3; });
    requestAnimationFrame(function step(now) {
      if (start === null) start = now;
      var t = (now - start) / 1000, spring = Math.exp(-9 * t) * Math.cos(26 * t) * power;
      if (t > 0.55) {
        mark.classList.remove("jolting");
        mark.style.cssText = "";
        jolting = false;
        return;
      }
      mark.style.setProperty("--split", (0.09 * spring * side).toFixed(4));
      mark.style.setProperty("--zoom", (1 + 0.035 * spring).toFixed(4));
      bands.forEach(function (b, i) { mark.style.setProperty("--b" + (i + 1), (b * spring).toFixed(4)); });
      requestAnimationFrame(step);
    });
  }
  mark.addEventListener("pointerenter", function () { jolt(0.8); });
  mark.addEventListener("click", function () { jolt(1); });
  (document.fonts ? document.fonts.ready : Promise.resolve()).then(function () { setTimeout(function () { jolt(1); }, 500); });

  // ----- Operators -----
  document.querySelectorAll(".op").forEach(function (op) {
    function play() {
      op.classList.remove("go");
      void op.offsetWidth;  // restarts the animation
      op.classList.add("go");
    }
    op.addEventListener("click", play);
    op.addEventListener("pointerenter", function (e) { if (e.pointerType === "mouse") play(); });
    op.addEventListener("animationend", function () { op.classList.remove("go"); });
  });

  // ----- Promo: nothing plays or downloads until it is asked for, so it can start with sound -----
  function $(id) { return document.getElementById(id); }
  var player = $("player"), promo = $("promo"), seek = $("seek"), length = 25;
  var ICONS = {
    play: "M7 4.5v15l12-7.5z", pause: "M6 5h4v14H6zM14 5h4v14h-4z",
    loud: "M15.5 8.5a5 5 0 0 1 0 7M18.5 5.5a9 9 0 0 1 0 13", muted: "M16 9.5l5 5M21 9.5l-5 5",
    grow: "M4 9V4h5M15 4h5v5M20 15v5h-5M9 20H4v-5", shrink: "M9 4v5H4M20 9h-5V4M15 20v-5h5M4 15h5v5"
  };
  promo.controls = false;  // the browser's own are only for when this script does not run
  function clock(t) { t = Math.floor(t); return Math.floor(t / 60) + ":" + ("0" + t % 60).slice(-2); }
  function showTime() {
    var t = promo.currentTime, text = clock(t) + " / " + clock(length);
    seek.value = t;
    seek.style.setProperty("--done", (100 * t / length).toFixed(2) + "%");
    seek.setAttribute("aria-valuetext", text);
    if ($("time").textContent !== text) $("time").textContent = text;
  }
  function follow() { showTime(); if (!promo.paused) requestAnimationFrame(follow); }
  function showState() {
    var idle = player.classList.contains("idle");
    $("play-icon").setAttribute("d", promo.paused ? ICONS.play : ICONS.pause);
    $("play-text").textContent = idle ? "Watch it, 25 seconds" : promo.paused ? "Play" : "Pause";
  }
  function toggle() {
    if (promo.paused) {
      player.classList.remove("idle");
      promo.play().catch(showState);
    } else promo.pause();
  }
  function go(t) { promo.currentTime = Math.max(0, Math.min(length - 0.05, t)); showTime(); }
  function toggleFull() {
    if (document.fullscreenElement) document.exitFullscreen();
    else if (player.requestFullscreen) player.requestFullscreen().catch(function () {});
    else if (promo.webkitEnterFullscreen) promo.webkitEnterFullscreen();  // iPhone
  }
  $("play").addEventListener("click", toggle);
  promo.addEventListener("click", toggle);
  promo.addEventListener("play", function () { showState(); follow(); });
  promo.addEventListener("pause", showState);
  promo.addEventListener("seeked", showTime);
  promo.addEventListener("timeupdate", showTime);
  promo.addEventListener("loadedmetadata", function () { length = promo.duration; seek.max = length; showTime(); });
  promo.addEventListener("ended", function () {
    if (document.fullscreenElement) document.exitFullscreen();
    player.classList.add("idle");
    promo.load();  // back to the poster
    showState();
  });
  seek.addEventListener("input", function () { go(+seek.value); });
  seek.addEventListener("keydown", function (e) {
    var step = {ArrowLeft: -2, ArrowDown: -2, ArrowRight: 2, ArrowUp: 2}[e.key];
    if (step) { e.preventDefault(); go(promo.currentTime + step); }
  });
  $("sound").addEventListener("click", function () { promo.muted = !promo.muted; });
  promo.addEventListener("volumechange", function () {
    $("sound-icon").setAttribute("d", promo.muted ? ICONS.muted : ICONS.loud);
    $("sound").setAttribute("aria-label", promo.muted ? "Unmute" : "Mute");
  });
  $("full").addEventListener("click", toggleFull);
  document.addEventListener("fullscreenchange", function () {
    var on = document.fullscreenElement === player;
    $("full-icon").setAttribute("d", on ? ICONS.shrink : ICONS.grow);
    $("full").setAttribute("aria-label", on ? "Exit full screen" : "Full screen");
  });

  // ----- The three styles play together, only while they are on screen -----
  var columns = document.getElementById("columns"), stylesButton = document.getElementById("styles-toggle");
  var clips = Array.prototype.slice.call(columns.querySelectorAll("video")), wanted = !calm.matches, visible = false;
  function update() {
    stylesButton.textContent = wanted ? "Pause" : "Play";
    clips.forEach(function (v) {
      if (wanted && visible) v.play().catch(function () {});
      else v.pause();
    });
  }
  clips[0].addEventListener("ended", function () {
    clips.forEach(function (v) { v.currentTime = 0; });
    update();
  });
  stylesButton.addEventListener("click", function () { wanted = !wanted; update(); });
  new IntersectionObserver(function (e) { visible = e[e.length - 1].isIntersecting; update(); }, {threshold: 0.2}).observe(columns);
  update();

  // ----- Texts, pictures and videos are not for copying -----
  // Links keep their menu, so they can still be opened in another tab.
  ["copy", "cut", "dragstart", "selectstart"].forEach(function (name) {
    document.addEventListener(name, function (e) { e.preventDefault(); });
  });
  document.addEventListener("contextmenu", function (e) {
    if (!e.target.closest("a")) e.preventDefault();
  });

  // ----- The button for this computer goes first -----
  if (/Mac/.test(navigator.platform) && navigator.maxTouchPoints < 2) {
    var mac = document.querySelector("[data-os=mac]"), windows = document.querySelector("[data-os=windows]");
    mac.parentNode.insertBefore(mac, windows);
    mac.classList.add("primary");
    windows.classList.remove("primary");
  }
})();
