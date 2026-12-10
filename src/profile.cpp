#include "profile.h"
#include "adblock.h"
#include "settings.h"
#include "startpage.h"
#include "vpn.h"


namespace {

WebProfile *g_persistent = nullptr;
QList<WebProfile *> g_profiles; // all open ones (normal and incognito)

void configure(WebProfile *profile)
{
    g_profiles.append(profile);
    QObject::connect(profile, &QObject::destroyed, [profile] { g_profiles.removeAll(profile); });
    StartPage::install(profile);
    AdBlock::instance()->start();
    Vpn::instance()->start(); // before the first page: if it was on, nothing goes out without it
    profile->setForceDark(forceDarkEnabled());

    // Is the page playing sound or video? Background tabs are frozen unless they are
    // (see WebView::checkBusy). Media elements not in the page (new Audio()) and Web
    // Audio count too. So does sound that stopped less than a minute ago: between two songs
    // of a playlist (a YouTube mix) nothing plays, and a tab frozen then would never load
    // the next one.
    profile->insertScript({QStringLiteral("cid-media-watch"), QStringLiteral(R"JS(
(() => {
  if (window.__cidPlaying) return;
  const media = new Set(), contexts = new Set();
  const play = HTMLMediaElement.prototype.play;
  HTMLMediaElement.prototype.play = function (...args) { media.add(new WeakRef(this)); return play.apply(this, args); };
  for (const name of ['AudioContext', 'webkitAudioContext']) {
    const Base = window[name];
    if (typeof Base !== 'function') continue;
    window[name] = class extends Base { constructor(...args) { super(...args); contexts.add(new WeakRef(this)); } };
  }
  const audible = (m) => m && !m.paused && !m.muted && m.volume > 0;
  const GRACE_MS = 60000;
  let lastSound = 0; // when something was last heard playing
  // A song that ends or is paused between two checks.
  for (const type of ['pause', 'ended', 'emptied'])
    document.addEventListener(type, (e) => {
      const m = e.target;
      if (m instanceof HTMLMediaElement && !m.muted && m.volume > 0) lastSound = Date.now();
    }, true);
  const playing = () => {
    for (const ref of media) { const m = ref.deref(); if (!m) media.delete(ref); else if (audible(m)) return true; }
    for (const ref of contexts) { const c = ref.deref(); if (!c) contexts.delete(ref); else if (c.state === 'running') return true; }
    return [...document.querySelectorAll('video, audio')].some(audible);
  };
  Object.defineProperty(window, '__cidPlaying', { value: () => {
    if (playing()) {
      lastSound = Date.now();
      return true;
    }
    return Date.now() - lastSound < GRACE_MS;
  } });
})();
)JS"), false, false});

    // YouTube ads: script only while the ad blocker is enabled.
    static const QString youtube = QString::fromUtf8(readFile(QStringLiteral(":/src/youtube.js")));
    auto applyYoutube = [profile](bool enabled) {
        if (enabled)
            profile->insertScript({QStringLiteral("cid-youtube-adblock"), youtube, false, false});
        else
            profile->removeScript(QStringLiteral("cid-youtube-adblock"));
    };
    applyYoutube(AdBlock::instance()->isEnabled());
    QObject::connect(AdBlock::instance(), &AdBlock::enabledChanged, profile, applyYoutube);
}

bool g_hardwareActive = true;

} // namespace

WebProfile *persistentProfile()
{
    if (!g_persistent) {
        g_persistent = new WebProfile(false);
        configure(g_persistent);
    }
    return g_persistent;
}

WebProfile *existingPersistentProfile()
{
    return g_persistent;
}

void destroyPersistentProfile()
{
    delete g_persistent;
    g_persistent = nullptr;
}

WebProfile *createPrivateProfile()
{
    auto *profile = new WebProfile(true);
    configure(profile);
    return profile;
}

bool hardwareAccelerationSetting()
{
    return appSettings().value(QStringLiteral("browser/hardwareAcceleration"), true).toBool();
}

void setHardwareAcceleration(bool on)
{
    appSettings().setValue(QStringLiteral("browser/hardwareAcceleration"), on);
}

bool hardwareAccelerationActive()
{
    return g_hardwareActive;
}

void applyHardwareAccelerationAtStartup(QByteArray &chromiumFlags)
{
    g_hardwareActive = hardwareAccelerationSetting();
    if (!g_hardwareActive) // all on the CPU: no protected video layers that screen capture sees as black
        chromiumFlags += " --disable-gpu --disable-gpu-compositing";
}

bool g_chromeStyle = true;

bool chromeStyleSetting()
{
    return appSettings().value(QStringLiteral("browser/chromeStyle"), true).toBool();
}

void setChromeStyle(bool on)
{
    appSettings().setValue(QStringLiteral("browser/chromeStyle"), on);
}

bool chromeStyleActive()
{
    return g_chromeStyle;
}

void applyChromeStyleAtStartup()
{
    g_chromeStyle = chromeStyleSetting();
}

bool forceDarkEnabled()
{
    return appSettings().value(QStringLiteral("appearance/forceDark"), false).toBool();
}

void setForceDark(bool on)
{
    appSettings().setValue(QStringLiteral("appearance/forceDark"), on);
    // To all open profiles (normal and incognito), live: no page needs reloading.
    for (WebProfile *profile : std::as_const(g_profiles))
        profile->setForceDark(on);
}
