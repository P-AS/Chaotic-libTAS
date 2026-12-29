/*
    Copyright 2015-2026 Clément Gallet <clement.gallet@ens-lyon.org>

    This file is part of libTAS.

    libTAS is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    libTAS is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with libTAS.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "AboutWindow.h"

#include "Context.h"
#include "config.h"
#include "../shared/version.h"
#define VK_NO_PROTOTYPES
#include "../external/vulkan_core.h"

#include <QtCore/QStringList>
#include <QtCore/QSysInfo>
#include <QtCore/QTimer>
#include <QtGui/QClipboard>
#include <QtGui/QFont>
#include <QtGui/QGuiApplication>
#include <QtGui/QOffscreenSurface>
#include <QtGui/QOpenGLContext>
#include <QtGui/QOpenGLFunctions>
#include <QtGui/QPainter>
#include <QtGui/QPixmap>
#include <QtSvg/QSvgRenderer>
#include <QtWidgets/QDialogButtonBox>
#include <QtWidgets/QFormLayout>
#include <QtWidgets/QLabel>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QVBoxLayout>

#include <dlfcn.h>
#include <filesystem>
#include <system_error>
#include <vector>

#ifdef __unix__
#include <cstdlib>
#include <cstring>
#include <xcb/xcb.h>
#endif

static const int LOGO_HEIGHT = 128;

#ifdef __unix__
/* Same check as in KeyMappingXcb */
static bool isXWayland(xcb_connection_t* conn)
{
    static const char name[] = "XWAYLAND";
    xcb_query_extension_reply_t* reply = xcb_query_extension_reply(conn, xcb_query_extension(conn, strlen(name), name), nullptr);
    const bool present = reply && reply->present;
    free(reply);
    return present;
}

/* Name and version of the X server, such as "Xorg Server 21.1.16" */
static QString xServerName(xcb_connection_t* conn)
{
    const xcb_setup_t* setup = xcb_get_setup(conn);
    const uint32_t release = setup->release_number;
    const QString vendor = QString::fromLatin1(xcb_setup_vendor(setup), xcb_setup_vendor_length(setup));

    /* Only the servers of X.Org are known to encode their version this way */
    if (!vendor.contains("X.Org"))
        return QString("%1 %2").arg(vendor).arg(release);

    const QString name = isXWayland(conn) ? "XWayland" : "Xorg Server";

    const uint32_t major = release / 10000000;
    const uint32_t minor = (release / 100000) % 100;
    const uint32_t patch = (release / 1000) % 100;
    const uint32_t snap = release % 1000;

    /* Since 21.1, the number starts with an additional 1 */
    if (major == 1 && minor > 20)
        return QString("%1 %2.%3.%4").arg(name).arg(minor).arg(patch).arg(snap);

    QString version = QString("%1 %2.%3.%4").arg(name).arg(major).arg(minor).arg(patch);
    if (snap)
        version += QString(".%1").arg(snap);
    return version;
}
#endif

/* Name of the OpenGL driver and GPU, or an empty string */
static QString openGLRenderer()
{
    QOffscreenSurface surface;
    surface.create();
    QOpenGLContext gl;
    if (!gl.create() || !gl.makeCurrent(&surface))
        return QString();

    const GLubyte* name = gl.functions()->glGetString(GL_RENDERER);
    const QString renderer = QString::fromUtf8(reinterpret_cast<const char*>(name));
    gl.doneCurrent();
    return renderer;
}

/* Names of all Vulkan devices. The Vulkan library is loaded here because it
 * may not be installed */
static QStringList vulkanRenderers()
{
    QStringList renderers;

#ifdef __APPLE__
    void* library = dlopen("libvulkan.1.dylib", RTLD_NOW | RTLD_LOCAL);
#else
    void* library = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
#endif
    if (!library)
        return renderers;

    auto getProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(library, "vkGetInstanceProcAddr"));
    auto createInstance = getProcAddr ? reinterpret_cast<PFN_vkCreateInstance>(getProcAddr(VK_NULL_HANDLE, "vkCreateInstance")) : nullptr;

    VkApplicationInfo appInfo = {};
    appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    appInfo.pApplicationName = "libTAS";
    appInfo.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo createInfo = {};
    createInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    createInfo.pApplicationInfo = &appInfo;

    VkInstance instance = VK_NULL_HANDLE;
    if (createInstance && createInstance(&createInfo, nullptr, &instance) == VK_SUCCESS) {
        auto enumerateDevices = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(getProcAddr(instance, "vkEnumeratePhysicalDevices"));
        auto getProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(getProcAddr(instance, "vkGetPhysicalDeviceProperties"));
        auto destroyInstance = reinterpret_cast<PFN_vkDestroyInstance>(getProcAddr(instance, "vkDestroyInstance"));

        uint32_t count = 0;
        if (enumerateDevices(instance, &count, nullptr) == VK_SUCCESS && count > 0) {
            std::vector<VkPhysicalDevice> devices(count);
            if (enumerateDevices(instance, &count, devices.data()) >= VK_SUCCESS) {
                for (uint32_t i = 0; i < count; i++) {
                    VkPhysicalDeviceProperties properties;
                    getProperties(devices[i], &properties);
                    renderers << QString::fromUtf8(properties.deviceName);
                }
            }
        }
        destroyInstance(instance, nullptr);
    }

    dlclose(library);
    return renderers;
}

AboutWindow::AboutWindow(Context* c, QWidget *parent) : QDialog(parent), context(c)
{
    setWindowTitle(tr("About Chaotic libTAS"));

    /* Draw the logo at the resolution of the screen */
    QSvgRenderer renderer(QString(":/logo.svg"));
    const QSize logoSize = renderer.defaultSize().scaled(LOGO_HEIGHT * 2, LOGO_HEIGHT, Qt::KeepAspectRatio);
    QPixmap logo(logoSize * devicePixelRatioF());
    logo.fill(Qt::transparent);
    QPainter painter(&logo);
    renderer.render(&painter);
    painter.end();
    logo.setDevicePixelRatio(devicePixelRatioF());
    QLabel* logoLabel = new QLabel();
    logoLabel->setPixmap(logo);
    logoLabel->setAlignment(Qt::AlignCenter);

    QString version = QString("Chaotic libTAS %1.%2.%3").arg(MAJORVERSION).arg(MINORVERSION).arg(PATCHVERSION);
#ifdef LIBTAS_NIGHTLY
    version += QString(" nightly %1").arg(LIBTAS_NIGHTLY);
#endif
    QLabel* versionLabel = new QLabel(version);
    versionLabel->setAlignment(Qt::AlignCenter);
    QFont versionFont = versionLabel->font();
    versionFont.setBold(true);
    versionFont.setPointSizeF(versionFont.pointSizeF() * 1.6);
    versionLabel->setFont(versionFont);

    QStringList copiedLines(version);
    QFormLayout* infoLayout = new QFormLayout;
    infoLayout->setFormAlignment(Qt::AlignHCenter | Qt::AlignTop);
    infoLayout->setLabelAlignment(Qt::AlignRight);
    const auto lines = buildInfo();
    for (const auto& line : lines) {
        QLabel* valueLabel = new QLabel(line.second);
        valueLabel->setTextFormat(Qt::PlainText);
        valueLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
        infoLayout->addRow(line.first + ":", valueLabel);
        copiedLines << line.first + ": " + QString(line.second).replace('\n', ", ");
    }

    QDialogButtonBox* buttonBox = new QDialogButtonBox(QDialogButtonBox::Close);
    connect(buttonBox, &QDialogButtonBox::rejected, this, &QDialog::reject);

    QPushButton* copyButton = buttonBox->addButton(tr("Copy"), QDialogButtonBox::ActionRole);
    copyButton->setToolTip(tr("Copy the version and the information above, for example for a bug report"));
    copyButton->setAutoDefault(false);
    const QString copiedText = copiedLines.join('\n');
    connect(copyButton, &QAbstractButton::clicked, this, [copyButton, copiedText] {
        QGuiApplication::clipboard()->setText(copiedText);
        copyButton->setText(tr("Copied"));
        QTimer::singleShot(1500, copyButton, [copyButton] { copyButton->setText(tr("Copy")); });
    });

    QVBoxLayout* mainLayout = new QVBoxLayout;
    mainLayout->setSpacing(12);
    mainLayout->addWidget(logoLabel);
    mainLayout->addWidget(versionLabel);
    mainLayout->addLayout(infoLayout);
    mainLayout->addWidget(buttonBox);
    mainLayout->setSizeConstraint(QLayout::SetFixedSize);
    setLayout(mainLayout);
}

QList<QPair<QString, QString>> AboutWindow::buildInfo() const
{
    QList<QPair<QString, QString>> info;

#ifdef LIBTAS_INTERIM_COMMIT
    QString commit = LIBTAS_INTERIM_COMMIT;
#ifdef LIBTAS_INTERIM_BRANCH
    commit += QString(" (%1)").arg(LIBTAS_INTERIM_BRANCH);
#endif
    info.append({tr("Commit"), commit});
#ifdef LIBTAS_INTERIM_DATE
    info.append({tr("Commit date"), LIBTAS_INTERIM_DATE});
#endif
#else
    info.append({tr("Build"), tr("release")});
#endif

    /* The names of Qt are the same on every system, unlike the ones of uname */
    info.append({tr("CPU architecture"), QSysInfo::buildCpuArchitecture()});

    std::error_code ec;
    info.append({tr("32-bit games"), std::filesystem::exists(context->libtas32path, ec) ? tr("supported") : tr("not supported")});

#if defined(__clang__)
    info.append({tr("Compiler"), "Clang " __clang_version__});
#elif defined(__GNUC__)
    info.append({tr("Compiler"), "GCC " __VERSION__});
#endif

    QString qt = qVersion();
    if (qt != QT_VERSION_STR)
        qt += tr(" (built with %1)").arg(QT_VERSION_STR);
    info.append({tr("Qt"), qt});

    if (qEnvironmentVariableIsSet("APPIMAGE"))
        info.append({tr("Package"), "AppImage"});
    info.append({tr("System Distribution"), QSysInfo::prettyProductName()});
    info.append({tr("Kernel"), QSysInfo::kernelType() + " " + QSysInfo::kernelVersion()});
    info.append({tr("Display"), QGuiApplication::platformName()});

    QString xServer = tr("Unavailable");
#ifdef __unix__
    if (context->conn && !xcb_connection_has_error(context->conn))
        xServer = xServerName(context->conn);
#endif
    info.append({tr("X11 server"), xServer});

    /* The Anylinux AppImage has its own OpenGL drivers and no Vulkan, while
     * games use the drivers of the system */
    const bool bundledDrivers = qEnvironmentVariableIsSet("SHARUN_DIR");

    QString openGL = openGLRenderer();
    if (openGL.isEmpty())
        openGL = tr("Unavailable");
    else if (bundledDrivers)
        openGL += tr(" (driver of the AppImage)");
    info.append({tr("OpenGL renderer"), openGL});

    QString vulkan = vulkanRenderers().join('\n');
    if (vulkan.isEmpty())
        vulkan = bundledDrivers ? tr("unknown, not included in the AppImage") : tr("Unavailable");
    info.append({tr("Vulkan renderer"), vulkan});

    return info;
}
