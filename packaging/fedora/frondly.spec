Name:           frondly
Version:        0.10.0
Release:        1%{?dist}
Summary:        Sync Palm and Windows Mobile handhelds

License:        GPL-3.0-only AND MIT AND Unlicense AND LicenseRef-Fedora-Public-Domain
URL:            https://github.com/roge-rm/frondly
Source0:        %{name}-%{version}.tar.xz

BuildRequires:  appstream
BuildRequires:  clang19
BuildRequires:  cmake >= 3.20
BuildRequires:  desktop-file-utils
BuildRequires:  gcc
BuildRequires:  gcc-c++
BuildRequires:  git-core
BuildRequires:  lld19
BuildRequires:  llvm19
BuildRequires:  make
BuildRequires:  mingw32-binutils
BuildRequires:  mingw32-gcc-c++
BuildRequires:  mingw64-binutils
BuildRequires:  mingw64-gcc-c++
BuildRequires:  ninja-build
BuildRequires:  openssl
BuildRequires:  python3
BuildRequires:  pkgconfig(Qt6Network) >= 6.5
BuildRequires:  pkgconfig(Qt6Multimedia) >= 6.5
BuildRequires:  pkgconfig(Qt6SerialPort) >= 6.5
BuildRequires:  pkgconfig(Qt6Widgets) >= 6.5
BuildRequires:  pkgconfig(Qt6Xml) >= 6.5
BuildRequires:  pkgconfig(libebook-1.2)
BuildRequires:  pkgconfig(libecal-2.0)
BuildRequires:  pkgconfig(libedataserver-1.2)
BuildRequires:  pkgconfig(libical)
BuildRequires:  pkgconfig(slirp)
BuildRequires:  /usr/bin/dbus-run-session

Suggests:       7zip
Suggests:       innoextract
Suggests:       msitools
Suggests:       unshield
Suggests:       wine
Provides:       bundled(miniz) = 1.15
Provides:       bundled(sqlite) = 3.50.4

%description
Frondly syncs contacts, calendars, tasks and memos with Palm and Windows
Mobile handhelds. It backs up Palm databases, copies Windows Mobile files
and queues handheld apps for installation.

%prep
%autosetup

%build
%cmake -G Ninja \
    -DCMAKE_INSTALL_DOCDIR=%{_licensedir}/%{name} \
    -DFRONDLY_TEST_CONNECTION=ON \
    -DFRONDLY_TEST_ONENOTE=ON \
    -DFRONDLY_TEST_HOST=ON -DFRONDLY_TEST_PIM=ON
%cmake_build

%install
%cmake_install
# RPM only strips Linux programs.
helpers=%{buildroot}%{_libexecdir}/frondly
x86_64-w64-mingw32-strip $helpers/installer-shims/*.exe $helpers/installer-shims/*.dll
i686-w64-mingw32-strip $helpers/installer-shims/x86/*.exe $helpers/installer-shims/x86/*.dll $helpers/onenote-helpers/desktop.exe

%check
# Qt sends its messages to the journal without this.
export QT_FORCE_STDERR_LOGGING=1
%ctest
desktop-file-validate %{buildroot}%{_datadir}/applications/com.rm.frondly.desktop
appstreamcli validate --no-net %{buildroot}%{_datadir}/metainfo/com.rm.frondly.metainfo.xml

%files
# Lets Frondly alone listen on ActiveSync's port 990.
%caps(cap_net_bind_service=ep) %{_bindir}/frondly
%{_libexecdir}/frondly/
%{_datadir}/applications/com.rm.frondly.desktop
%{_datadir}/icons/hicolor/256x256/apps/com.rm.frondly.png
%{_datadir}/metainfo/com.rm.frondly.metainfo.xml
%{_prefix}/lib/udev/rules.d/70-frondly.rules
%doc README.md docs
%license %{_licensedir}/%{name}/

%changelog
* Wed Dec 30 2026 Dan <roge-rm@users.noreply.github.com> - 0.10.0-1
- Update Palm and Windows sync, compare duplicates and browse Psion EPOC drives.

* Mon Dec 28 2026 Dan <roge-rm@users.noreply.github.com> - 0.9.0-1
- Add handheld file browsing, folder backups and new organiser views.

* Mon Dec 28 2026 Dan <roge-rm@users.noreply.github.com> - 0.8.0-1
- Add read-only backups, recovery, sync rules and infrared through Pollen.

* Sat Dec 26 2026 Dan <roge-rm@users.noreply.github.com> - 0.7.0-1
- Add the USB rule and libslirp for Pocket PC and Windows Mobile

* Thu Dec 24 2026 Dan <roge-rm@users.noreply.github.com> - 0.6.0-1
- Let Frondly listen on port 990 for Windows Mobile
- Strip the Windows helpers and include the guides

* Mon Dec 21 2026 Dan <roge-rm@users.noreply.github.com> - 0.5.0-1
- Package Frondly for Fedora
