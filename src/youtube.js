// ==UserScript==
// @match https://www.youtube.com/*
// @match https://m.youtube.com/*
// @match https://music.youtube.com/*
// @match https://www.youtube-nocookie.com/*
// ==/UserScript==

// YouTube ad blocking (only injected when the ad blocker is on), the fallback: uBlock's
// scriptlets take the ads out of the player's data, with uBlock's answers to YouTube's
// counter-measures, kept up to date by its lists (see scriptlets.h). Should a video ad
// start anyway (YouTube changed something the lists haven't caught up with yet), this
// keeps it out of sight and skips it.
(() => {
    'use strict';

    // While a video ad is on (until it is skipped, below), the player: it stays black,
    // nothing of the ad is seen. Transparent rather than hidden, so that its skip button can
    // still be clicked. The ad slots of the page (#player-ads, ytd-ad-slot-renderer…) are
    // left to the lists: YouTube checks whether they are hidden and, if they are, shows its
    // anti-adblock notice and holds the player back (uBlock even keeps #player-ads shown).
    const css = `
        .html5-video-player:is(.ad-showing, .ad-interrupting) :is(video, .video-ads,
            .ytp-ad-module, .ytp-ad-player-overlay-layout, .ytp-chrome-top, .ytp-chrome-bottom,
            .ytp-gradient-top, .ytp-gradient-bottom, .ytp-ad-persistent-progress-bar-container)
        { opacity: 0 !important; }`;
    const addStyle = () => {
        const style = document.createElement('style');
        style.textContent = css;
        (document.head || document.documentElement).appendChild(style);
    };
    if (document.documentElement)
        addStyle();
    else
        document.addEventListener('DOMContentLoaded', addStyle, { once: true });

    // If a video ad starts anyway, it goes to its last moment and plays that out, muted at
    // 16x, and its skip button is clicked as soon as there is one. The player ignores clicks
    // that don't come from the user, so CID makes that one; and an ad may end on a card
    // that waits for it. Speed and sound are put back once the ad is over.
    let saved = null; // the video's speed and muting before the ad
    let lastSkip = 0;
    const ask = console.debug.bind(console); // the page may replace console's own
    setInterval(() => {
        const player = document.querySelector('.html5-video-player');
        const video = player && player.querySelector('video');
        if (!video)
            return;
        if (!player.classList.contains('ad-showing')) {
            if (saved) {
                video.playbackRate = saved.rate;
                video.muted = saved.muted;
                saved = null;
            }
            return;
        }
        if (!saved)
            saved = { rate: video.playbackRate > 2 ? 1 : video.playbackRate, muted: video.muted };
        video.muted = true;
        if (video.playbackRate !== 16)
            video.playbackRate = 16;
        // A long ad would still take a while (it can't play faster than it downloads): on to
        // its last moment, which it then plays to the end by itself.
        if (Number.isFinite(video.duration) && video.duration > 1 && video.currentTime < video.duration - 0.5)
            video.currentTime = video.duration - 0.2;
        if (video.paused && video.readyState >= 2)
            video.play().catch(() => {});
        // Its skip button, once shown (also on the card it may end on): CID clicks it, as
        // the user would (see OnConsoleMessage in webview.cpp).
        const skip = player.querySelector('.ytp-skip-ad-button, .ytp-ad-skip-button, .ytp-ad-skip-button-modern');
        const box = skip && skip.getBoundingClientRect();
        if (box && box.width > 0 && box.height > 0 && getComputedStyle(skip).visibility !== 'hidden'
            && Date.now() - lastSkip > 1000) {
            lastSkip = Date.now();
            ask(`cid-youtube-skip ${box.left + box.width / 2} ${box.top + box.height / 2}`);
        }
    }, 250);
})();
