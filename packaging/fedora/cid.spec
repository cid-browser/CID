# CID RPM package built from an already staged install (see build-rpm.sh).
# AutoReqProv disabled: dependencies are the ones below (Fedora's Qt packages); CEF
# (libcef.so and its resources) is in the package, in /usr/lib/cid.
Name:           cid
Version:        %{cid_version}
Release:        6%{?dist}
Summary:        Lightweight Chromium-based web browser (CEF)
License:        Proprietary
URL:            https://github.com/Mruiz-afk/O2
BuildArch:      x86_64
AutoReqProv:    no
Requires:       qt6-qtbase >= 6.8
Requires:       qt6-qtbase-gui >= 6.8
Recommends:     tor

%global debug_package %{nil}
%global __os_install_post %{nil}

%description
CID is a minimal, fast Chromium-based web browser (CEF):
tabs integrated into the title bar, ad blocker, browser-only VPN
(Tor or WireGuard), page translator and Chrome extensions.

%install
cp -a %{_stagedir}/. %{buildroot}/

%files
%{_bindir}/cid
%{_bindir}/wireproxy
%{_prefix}/lib/cid
%{_datadir}/applications/cid.desktop
%{_datadir}/icons/hicolor/*/apps/cid.png

%post
touch --no-create %{_datadir}/icons/hicolor &>/dev/null || :
update-desktop-database %{_datadir}/applications &>/dev/null || :

%postun
touch --no-create %{_datadir}/icons/hicolor &>/dev/null || :
update-desktop-database %{_datadir}/applications &>/dev/null || :
