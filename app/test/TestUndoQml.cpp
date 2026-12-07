/** @file TestUndoQml.cpp
 * @brief 实际 QML 删除与选择器失效路径回归测试
 */
#include "ComponentData.h"
#include "Docking.h"
#include "FeatureContext.h"
#include "FeatureHandler.h"
#include "FeatureRegistrar.h"
#include "FeatureSystem.h"
#include "GeometryBuilder.h"
#include "GeometryData.h"
#include "MeshData.h"
#include "ModelLayer.h"
#include "QFeatureInfo.h"
#include "QModelManager.h"
#include "QModelQuery.h"
#include "QRenderWindow.h"
#include "QSelection.h"
#include "SessionQuery.h"
#include "TreeModel.h"
#include "TreeModelTestHelpers.h"
#include <QEventLoop>
#include <QFile>
#include <QGuiApplication>
#include <QItemSelectionModel>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickVTKItem.h>
#include <QQuickItem>
#include <QQuickWindow>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <limits>
#include <map>
#include <string>
#include <utility>

Q_IMPORT_QML_PLUGIN(app_corePlugin)
Q_IMPORT_QML_PLUGIN(app_modelPlugin)
Q_IMPORT_QML_PLUGIN(app_renderPlugin)
Q_IMPORT_QML_PLUGIN(app_model_systemsPlugin)
Q_IMPORT_QML_PLUGIN(app_model_systems_editPlugin)
Q_IMPORT_QML_PLUGIN(app_model_systems_featurePlugin)

namespace {
class ManySelectors : public systems::feature::FeatureHandler {
public:
    void setup(systems::feature::FeatureRegistrar& reg, systems::feature::FeatureContext&) override
    {
        for (int i = 0; i < 50; ++i)
            reg.addParameter({ ArgTypeEnum::Selector, "目标", "Face", "" });
    }
    std::any execute(systems::feature::FeatureContext& ctx) override
    {
        return ctx.model.addModel("undo fixture", { });
    }
};
QGuiApplication& application()
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("QT_QUICK_BACKEND", "software");
    qputenv("QT_FORCE_STDERR_LOGGING", "1");
    static int argc = 1;
    static char name[] = "TestUndoQml";
    static char* argv[] = { name, nullptr };
    static QGuiApplication app(argc, argv);
    return app;
}
std::unique_ptr<QObject> load(QQmlEngine& engine, const char* file, const QVariantMap& properties = { })
{
    const QUrl url(QString("qrc:/undo-ui/") + file);
    QQmlComponent component(&engine);
    if (QString(file) == "ObjectTree.qml") {
        QFile source(":" + url.path());
        REQUIRE(source.open(QIODevice::ReadOnly));
        component.setData("import UndoUi 1.0\n" + source.readAll(), url);
    } else {
        component.loadUrl(url);
    }
    INFO(component.errorString().toStdString());
    REQUIRE(component.isReady());
    std::unique_ptr<QObject> object(component.createWithInitialProperties(properties));
    INFO(component.errorString().toStdString());
    REQUIRE(object);
    return object;
}
struct QmlFixture {
    enum class Components { All, ObjectTreeOnly };

    QTemporaryDir directory;
    std::string executable;
    QQmlEngine engine;
    std::unique_ptr<QObject> session;
    std::unique_ptr<QObject> sidebar;
    std::unique_ptr<QObject> tree;
    std::unique_ptr<QObject> viewport;
    QModelManager* manager;
    QObject* app;
    QObject* selection_state;

    explicit QmlFixture(Components components = Components::All)
    {
        static const int tree_type = qmlRegisterType<TreeModel>("UndoUi", 1, 0, "TreeModel");
        static const int theme_type = qmlRegisterSingletonType(QUrl("qrc:/undo-ui/Theme.qml"), "UndoUi", 1, 0, "Theme");
        REQUIRE(directory.isValid());
        executable = (directory.path() + "/isolated/Test.exe").toStdString();
        QModelManager::argv0 = executable;
        engine.rootContext()->setContextProperty("Theme", engine.singletonInstance<QObject*>(theme_type));
        if (components == Components::All) {
            session = load(engine, "OperationSession.qml");
            sidebar = load(engine, "SideBar.qml", { { "session", QVariant::fromValue(session.get()) } });
        }
        tree = load(engine, "ObjectTree.qml");
        if (components == Components::All)
            viewport = load(engine, "CentralRenderArea.qml");
        manager = engine.singletonInstance<QModelManager*>("app.model", "QModelManager");
        app = engine.singletonInstance<QObject*>("app.core", "App");
        REQUIRE(manager);
        REQUIRE(app);
        selection_state = app->property("selection").value<QObject*>();
        REQUIRE(selection_state);
    }
    ~QmlFixture()
    {
        app->setProperty("activeOperation", QVariant::fromValue(QJSValue(QJSValue::NullValue)));
        QModelManager::argv0 = { };
    }
};

// 结构事件即时同步；这里只泵一次事件循环，让实际 QML 链路完成收尾。
void pumpEvents()
{
    QCoreApplication::processEvents();
}

void clickAt(QQuickWindow& host, const QPointF& pos, Qt::MouseButton button,
    Qt::KeyboardModifiers modifiers = Qt::NoModifier)
{
    const QPointF global_pos = host.mapToGlobal(pos.toPoint());
    QMouseEvent press(QEvent::MouseButtonPress, pos, global_pos, button, button, modifiers);
    QCoreApplication::sendEvent(&host, &press);
    QMouseEvent release(QEvent::MouseButtonRelease, pos, global_pos, button, Qt::NoButton, modifiers);
    QCoreApplication::sendEvent(&host, &release);
    pumpEvents();
}

void clickItem(QQuickWindow& host, QQuickItem& item, Qt::MouseButton button = Qt::LeftButton,
    Qt::KeyboardModifiers modifiers = Qt::NoModifier)
{
    clickAt(host, host.contentItem()->mapFromItem(&item, item.width() / 2, item.height() / 2), button, modifiers);
}

QObject* findMenuItem(QObject& owner, QObject& menu, const QString& text)
{
    for (auto* child : owner.findChildren<QObject*>()) {
        if (child->property("menu").value<QObject*>() == &menu && child->property("text").toString() == text)
            return child;
    }
    return nullptr;
}

}

TEST_CASE("Actual scalar editor completes range actions without intermediate requests", "[QML][scalar-range][no-window]")
{
    application();
    QmlFixture f;
    auto ranges = load(f.engine, "ScalarRangeState.qml");
    REQUIRE(f.selection_state->setProperty("activeComponentId", 7));
    auto panel = load(f.engine, "AttributeRenderPanel.qml", { { "rangeState", QVariant::fromValue(ranges.get()) } });
    f.engine.globalObject().setProperty("ranges", f.engine.newQObject(ranges.get()));
    f.engine.globalObject().setProperty("panel", f.engine.newQObject(panel.get()));
    auto setup = f.engine.evaluate(R"JS(
        var requests = [], cancellations = [], histogramRequests = 0;
        var histogramData = {counts: Array(32).fill(1), edges: Array.from({length:33}, (_, i) => i / 32)};
        ranges.query = {
            getComponentAttriInfo: function() {return [{name:'value', attrType:2, componentCount:1}, {name:'vector', attrType:2, componentCount:3}];},
            scalarHistogramInfo: function() { ++histogramRequests; return histogramData; }
        };
        ranges.renderWindow = {
            scalarRangeInfo: function(component) {return component === 8 ? [10, 20] : [0.25, 0.751234567];},
            setAttriMode: function(component, attribute, mode, args) {
                requests.push({component:component, attribute:attribute, mode:mode, configuration:args});
            },
            cancelComponentAttri: function(component) {cancellations.push(component);}
        };
        var key = ranges.ensure(7, 'value');
        panel.attributes = [{name:'value', displayName:'value', typeName:'面', attrType:2, componentCount:1}];
        panel.selectedIndex = 0;
        panel.rangeMetadata = ranges.rangeInfo(7, 'value');
        panel.selectedKey = key;
        ranges.apply(key);
    )JS");
    INFO(setup.toString().toStdString());
    REQUIRE_FALSE(setup.isError());
    // 等待 QML 同一轮事件中安排的失焦提交和直方图刷新。
    auto settle_updates = [] { QCoreApplication::processEvents(QEventLoop::AllEvents, 10); };
    auto* mode = panel->findChild<QObject*>("attributeRenderMode");
    auto* lower = panel->findChild<QObject*>("scalarRangeLower");
    auto* link = panel->findChild<QObject*>("scalarRangeLink");
    REQUIRE(mode);
    REQUIRE(lower);
    REQUIRE(link);
    REQUIRE(mode->setProperty("currentIndex", 1));
    settle_updates();
    REQUIRE(link->property("enabled").toBool());
    REQUIRE(QMetaObject::invokeMethod(link, "clicked"));
    f.engine.evaluate("requests = []");
    auto* editor = panel->findChild<QObject*>("scalarRangeEditor");
    auto* reset = panel->findChild<QObject*>("scalarRangeReset");
    auto* display = panel->findChild<QObject*>("scalarDisplayMode");
    REQUIRE(editor);
    REQUIRE(reset);
    REQUIRE(display);
    CHECK(editor->property("displayMode").toBool());
    auto* mapping = panel->findChild<QObject*>("scalarMappingMode");
    REQUIRE(mapping);
    // 既有范围回归明确选择映射模式，默认模式另在下方验证。
    REQUIRE(QMetaObject::invokeMethod(mapping, "clicked"));
    f.engine.globalObject().setProperty("editor", f.engine.newQObject(editor));
    // 使用生产输入信号，不直接构造输入草稿。
    auto edit_lower = [&](const char* text) {
        REQUIRE(lower->setProperty("text", text));
        REQUIRE(QMetaObject::invokeMethod(lower, "textEdited"));
    };
    auto check = [&](const char* script) {
        auto value = f.engine.evaluate(QString::fromUtf8(script));
        INFO(script);
        INFO(value.toString().toStdString());
        REQUIRE_FALSE(value.isError());
        CHECK(value.toBool());
    };
    SECTION("visible range precedes mapping and arrow keys follow the visual order")
    {
        auto* editor_item = qobject_cast<QQuickItem*>(editor);
        auto* display_item = qobject_cast<QQuickItem*>(display);
        auto* mapping_item = qobject_cast<QQuickItem*>(mapping);
        auto* link_item = qobject_cast<QQuickItem*>(link);
        REQUIRE(editor_item);
        REQUIRE(display_item);
        REQUIRE(mapping_item);
        REQUIRE(link_item);
        editor_item->setWidth(320);
        editor_item->setHeight(editor_item->implicitHeight());
        editor_item->ensurePolished();
        for (auto* child : editor_item->findChildren<QQuickItem*>())
            child->ensurePolished();
        CHECK(display_item->x() < link_item->x());
        CHECK(link_item->x() < mapping_item->x());

        QQuickWindow host;
        auto* panel_item = qobject_cast<QQuickItem*>(panel.get());
        REQUIRE(panel_item);
        panel_item->setParentItem(host.contentItem());
        const auto detach = qScopeGuard([&] { panel_item->setParentItem(nullptr); });
        mapping_item->forceActiveFocus();
        QKeyEvent left(QEvent::KeyPress, Qt::Key_Left, Qt::NoModifier);
        QCoreApplication::sendEvent(&host, &left);
        CHECK(display_item->hasActiveFocus());
        CHECK(editor->property("displayMode").toBool());
        QKeyEvent right(QEvent::KeyPress, Qt::Key_Right, Qt::NoModifier);
        QCoreApplication::sendEvent(&host, &right);
        CHECK(mapping_item->hasActiveFocus());
        CHECK_FALSE(editor->property("displayMode").toBool());
        CHECK_FALSE(host.isVisible());
        check("requests.length === 0 && !ranges.parameters(key).filtered");
    }
    SECTION("range labels and hover have separate display precision")
    {
        const double minimum = 0.3777463502849451;
        const double maximum = 0.9998414807984265;
        auto setup = f.engine.evaluate(R"JS(
            ranges.renderWindow.scalarRangeInfo = function() { return [0.3777463502849451,0.9998414807984265]; };
            panel.rangeMetadata = ranges.rangeInfo(7,'value');
            var parameters = Object.assign({},ranges.parameters(key),{
                mappingLower:panel.rangeMetadata.minimum, mappingUpper:panel.rangeMetadata.maximum,
                displayLower:panel.rangeMetadata.minimum, displayUpper:panel.rangeMetadata.maximum
            });
            ranges.save(key,parameters);
            panel.histogramData = {edges:[parameters.mappingLower,parameters.mappingUpper], counts:[1]};
        )JS");
        REQUIRE_FALSE(setup.isError());
        auto* original_lower = panel->findChild<QObject*>("scalarOriginalLower");
        auto* original_upper = panel->findChild<QObject*>("scalarOriginalUpper");
        auto* upper = panel->findChild<QObject*>("scalarRangeUpper");
        REQUIRE(original_lower);
        REQUIRE(original_upper);
        REQUIRE(upper);
        const auto min_text = QString::asprintf("%.3g",minimum);
        const auto max_text = QString::asprintf("%.3g",maximum);
        CHECK(original_lower->property("text").toString() == min_text);
        CHECK(original_upper->property("text").toString() == max_text);
        CHECK(lower->property("text").toString() == min_text);
        CHECK(upper->property("text").toString() == max_text);
        check(R"JS(editor.histogramBinText(0).startsWith('区间：0.3777–0.9998\n数量：1')
            && editor.histogramBinText(0, true) === '区间：[0.3777463502849451, 0.9998414807984265]\n数量：1')JS");

        // 四位数字重合时，简写提高到能区分当前两个箱界的精度。
        check(R"JS(
            panel.histogramData = {edges:[1.2344511,1.2344523], counts:[1]};
            editor.histogramBinText(0).startsWith('区间：1.234451–1.234452\n数量：1')
                && editor.histogramBinText(0, true) === '区间：[1.2344511, 1.2344523]\n数量：1'
        )JS");

        // 只编辑一端时，未编辑端仍使用原始精确值。
        edit_lower("0.4");
        REQUIRE(QMetaObject::invokeMethod(editor,"finishEditing"));
        check("requests.length === 1 && requests[0].configuration.scalar_range[1] === 0.9998414807984265");
        CHECK(upper->property("text").toString() == max_text);
    }
    SECTION("folding preserves active filtering and height mode through source refresh")
    {
        auto* toggle = panel->findChild<QObject*>("scalarRangeToggle");
        auto* scale = panel->findChild<QObject*>("scalarHistogramScale");
        auto* summary = panel->findChild<QObject*>("scalarRangeSummary");
        REQUIRE(toggle);
        REQUIRE(scale);
        REQUIRE(summary);
        CHECK(editor->property("expanded").toBool());
        CHECK(toggle->property("text").toString().startsWith(QStringLiteral("▾")));
        REQUIRE(QMetaObject::invokeMethod(display, "clicked"));
        edit_lower("0.4");
        REQUIRE(QMetaObject::invokeMethod(editor, "finishEditing"));
        REQUIRE(QMetaObject::invokeMethod(scale, "toggle"));
        check("requests.length === 1 && ranges.parameters(key).filtered && ranges.parameters(key).linked");
        f.engine.evaluate("var beforeFold = JSON.stringify(ranges.parameters(key)); var beforeConfig = JSON.stringify(ranges.configuration(key)); var beforeActive = JSON.stringify(ranges.activeKeys)");
        REQUIRE(QMetaObject::invokeMethod(toggle, "clicked"));
        settle_updates();
        CHECK_FALSE(editor->property("expanded").toBool());
        CHECK(toggle->property("text").toString().startsWith(QStringLiteral("▸")));
        CHECK(summary->property("visible").toBool());
        CHECK(summary->property("text").toString().contains(QStringLiteral("可见单元 0.4")));
        for (const auto* name : { "scalarHistogramPlot", "scalarHistogramScale", "scalarOriginalRange", "scalarRangeSlider", "scalarRangeLower", "scalarRangeUpper", "scalarMappingMode", "scalarDisplayMode", "scalarRangeLink", "scalarRangeReset" }) {
            auto* control = panel->findChild<QObject*>(name);
            REQUIRE(control);
            CHECK_FALSE(control->property("visible").toBool());
        }
        check("histogramRequests === 1 && requests.length === 1 && cancellations.length === 0"
              " && JSON.stringify(ranges.parameters(key)) === beforeFold && JSON.stringify(ranges.configuration(key)) === beforeConfig"
              " && JSON.stringify(ranges.activeKeys) === beforeActive && editor.displayMode && editor.histogramLogarithmic");
        // 折叠期间更新源数据只刷新元信息，重新展开时才统计最新分布。
        f.engine.evaluate("histogramData = {counts:[2,3,4], edges:[0,1,2,3]}; var queriesBefore = histogramRequests");
        auto* viewport = f.viewport->findChild<QRenderWindow*>();
        REQUIRE(viewport);
        REQUIRE(QMetaObject::invokeMethod(viewport, "scalarRangeChanged", Q_ARG(Index, 7)));
        settle_updates();
        check("histogramRequests === queriesBefore");
        REQUIRE(QMetaObject::invokeMethod(toggle, "clicked"));
        settle_updates();
        CHECK(editor->property("expanded").toBool());
        CHECK_FALSE(summary->property("visible").toBool());
        CHECK(scale->property("visible").toBool());
        CHECK(scale->property("text").toString() == QStringLiteral("对数高度"));
        CHECK(lower->property("visible").toBool());
        CHECK(reset->property("visible").toBool());
        check("JSON.stringify(editor.histogramCounts) === '[2,3,4]' && requests.length === 1"
              " && JSON.stringify(ranges.parameters(key)) === beforeFold && JSON.stringify(ranges.configuration(key)) === beforeConfig"
              " && JSON.stringify(ranges.activeKeys) === beforeActive && editor.displayMode && editor.histogramLogarithmic");
    }
    SECTION("folding keeps invalid drafts and applying reveals their error")
    {
        QQuickWindow host;
        auto* panel_item = qobject_cast<QQuickItem*>(panel.get());
        auto* lower_item = qobject_cast<QQuickItem*>(lower);
        auto* toggle = panel->findChild<QQuickItem*>("scalarRangeToggle");
        REQUIRE(panel_item);
        REQUIRE(lower_item);
        REQUIRE(toggle);
        // 隐藏窗口提供真实的焦点上下文，整个测试不显示窗口。
        panel_item->setParentItem(host.contentItem());
        const auto detach = qScopeGuard([&] { panel_item->setParentItem(nullptr); });
        lower_item->forceActiveFocus();
        REQUIRE(lower_item->hasActiveFocus());
        edit_lower("0.333333333333");
        REQUIRE(QMetaObject::invokeMethod(toggle, "clicked"));
        REQUIRE(toggle->hasActiveFocus());
        CHECK_FALSE(lower_item->hasActiveFocus());
        settle_updates();
        CHECK_FALSE(editor->property("expanded").toBool());
        check("requests.length === 1 && ranges.parameters(key).mappingLower === 0.333333333333 && !editor.draft");

        REQUIRE(QMetaObject::invokeMethod(toggle, "clicked"));
        lower_item->forceActiveFocus();
        REQUIRE(lower_item->hasActiveFocus());
        edit_lower("-");
        REQUIRE(QMetaObject::invokeMethod(toggle, "clicked"));
        settle_updates();
        CHECK_FALSE(editor->property("expanded").toBool());
        CHECK_FALSE(host.isVisible());
        auto* apply = panel->findChild<QObject*>("attributeRenderApply");
        REQUIRE(apply);
        REQUIRE(apply->property("enabled").toBool());
        REQUIRE(QMetaObject::invokeMethod(apply, "clicked"));
        CHECK(editor->property("expanded").toBool());
        CHECK(lower->property("visible").toBool());
        CHECK(lower->property("text").toString() == "-");
        check("requests.length === 1 && editor.draft !== null && editor.rangeError.length > 0");
    }
    SECTION("folding returns height to the framed attribute list")
    {
        double panel_width = 360.0;
        SECTION("narrow panel") { panel_width = 280.0; }
        SECTION("regular panel") { }
        auto* panel_item = qobject_cast<QQuickItem*>(panel.get());
        auto* list = panel->findChild<QQuickItem*>("attributeRenderList");
        auto* frame = panel->findChild<QQuickItem*>("attributeRenderListFrame");
        auto* toggle = panel->findChild<QObject*>("scalarRangeToggle");
        auto* apply = panel->findChild<QQuickItem*>("attributeRenderApply");
        auto* cancel = panel->findChild<QQuickItem*>("attributeRenderCancel");
        REQUIRE(panel_item);
        REQUIRE(list);
        REQUIRE(frame);
        REQUIRE(toggle);
        REQUIRE(apply);
        REQUIRE(cancel);
        panel_item->setWidth(panel_width);
        panel_item->setHeight(700.0);
        // 无窗口测试显式完成父子布局的 polish，使检查针对实际分配的空间。
        auto settle_layout = [&] {
            for (int pass = 0; pass < 2; ++pass) {
                for (auto* item : panel->findChildren<QQuickItem*>())
                    item->ensurePolished();
                QCoreApplication::processEvents();
            }
        };
        settle_layout();
        REQUIRE(list->height() > 0);
        const double expanded_height = list->height();
        const double footer_y = apply->mapToItem(panel_item, QPointF()).y();
        CHECK(list->width() < frame->width());
        REQUIRE(QMetaObject::invokeMethod(toggle, "clicked"));
        settle_layout();
        CHECK(list->height() > expanded_height + 48);
        CHECK(apply->isVisible());
        CHECK(cancel->isVisible());
        CHECK(std::abs(apply->mapToItem(panel_item, QPointF()).y() - footer_y) < 1e-6);
        REQUIRE(QMetaObject::invokeMethod(toggle, "clicked"));
        settle_layout();
        CHECK(std::abs(list->height() - expanded_height) < 1e-6);
        check("requests.length === 0 && cancellations.length === 0");
    }
    SECTION("histogram follows source data only while the panel is visible")
    {
        auto* plot = panel->findChild<QQuickItem*>("scalarHistogramPlot");
        auto* scale = panel->findChild<QObject*>("scalarHistogramScale");
        auto* viewport = f.viewport->findChild<QRenderWindow*>();
        REQUIRE(plot);
        REQUIRE(scale);
        REQUIRE(viewport);
        CHECK_FALSE(scale->property("checked").toBool());
        CHECK(plot->isVisible());
        check("histogramRequests === 1 && editor.histogramCounts.length === 32");
        check(R"JS(editor.histogramBinText(0, true) === '区间：[0, 0.03125)\n数量：1'
            && editor.histogramBinText(31, true) === '区间：[0.96875, 1]\n数量：1')JS");

        REQUIRE(QMetaObject::invokeMethod(display, "clicked"));
        edit_lower("0.4");
        REQUIRE(QMetaObject::invokeMethod(editor, "finishEditing"));
        f.engine.evaluate("panel.refreshRangeMetadata(); panel.applySelectedAttribute(); panel.applySelectedAttribute()");
        REQUIRE(QMetaObject::invokeMethod(viewport, "scalarRangeChanged", Q_ARG(Index, 8)));
        settle_updates();
        check("histogramRequests === 1");

        // 挂在场景树内验证整面板显隐，保留子项继承的真实可见性。
        QQuickItem parent_item;
        auto* panel_item = qobject_cast<QQuickItem*>(panel.get());
        REQUIRE(panel_item);
        panel_item->setParentItem(&parent_item);
        const auto detach = qScopeGuard([&] { panel_item->setParentItem(nullptr); });
        panel_item->setSize(QSizeF(320, 600));
        panel_item->setVisible(false);
        f.engine.evaluate("histogramData = {counts:[0,1,1000000], edges:[0,0.25,0.5,0.75]}; var queriesBefore = histogramRequests");
        REQUIRE(QMetaObject::invokeMethod(viewport, "scalarRangeChanged", Q_ARG(Index, 7)));
        settle_updates();
        check("histogramRequests === queriesBefore");
        CHECK_FALSE(plot->isVisible());
        panel_item->setVisible(true);
        settle_updates();
        CHECK(plot->isVisible());
        check("JSON.stringify(editor.histogramCounts) === '[0,1,1000000]'");
        // 隐藏窗口下没有场景帧调度，显式分配图表所在的布局空间。
        panel->findChild<QQuickItem*>("attributeRenderLayout")->ensurePolished();
        qobject_cast<QQuickItem*>(editor)->ensurePolished();
        REQUIRE(plot->height() > 0);
        REQUIRE_FALSE(plot->childItems().isEmpty());
        for (auto* bar : plot->childItems().front()->childItems()) {
            const auto count = bar->property("modelData");
            if (count.isValid())
                CHECK(bar->height() == (count.toDouble() == 0 ? 0 : count.toDouble() == 1 ? 2
                                                                                          : plot->height()));
        }
        f.engine.evaluate("queriesBefore = histogramRequests");
        REQUIRE(QMetaObject::invokeMethod(scale, "toggle"));
        CHECK(scale->property("checked").toBool());
        check("histogramRequests === queriesBefore && editor.histogramBinText(1, true).endsWith('数量：1')");
        for (auto* bar : plot->childItems().front()->childItems()) {
            if (bar->property("modelData").toDouble() == 1)
                CHECK(bar->height() > 2);
        }
        // 大基值窄域仍按统计用的真实偏移显示相邻箱界。
        f.engine.evaluate("histogramData = {counts:[1,2], edges:[0,0.000025,0.00005], origin:1.234567}");
        REQUIRE(QMetaObject::invokeMethod(viewport, "scalarRangeChanged", Q_ARG(Index, 7)));
        settle_updates();
        check(R"JS(editor.histogramBinText(0).startsWith('相对 1.235 的偏移简写：')
            && editor.histogramBinText(0, true) === '相对 1.234567 的偏移：[0, 0.000025)\n数量：1'
            && editor.histogramBinText(1, true) === '相对 1.234567 的偏移：[0.000025, 0.00005]\n数量：2')JS");

        f.engine.evaluate("histogramData = {}");
        REQUIRE(QMetaObject::invokeMethod(viewport, "scalarRangeChanged", Q_ARG(Index, 7)));
        settle_updates();
        CHECK_FALSE(plot->isVisible());
    }
    SECTION("text mapping can exceed the source range while visible cells clamp")
    {
        auto* upper = panel->findChild<QObject*>("scalarRangeUpper");
        REQUIRE(upper);
        REQUIRE(QMetaObject::invokeMethod(link, "clicked"));
        f.engine.evaluate("requests = []");
        edit_lower("-1");
        REQUIRE(upper->setProperty("text", "2"));
        REQUIRE(QMetaObject::invokeMethod(upper, "textEdited"));
        REQUIRE(QMetaObject::invokeMethod(editor, "finishEditing"));
        check("requests.length === 1 && JSON.stringify(requests[0].configuration.scalar_range) === '[-1,2]'"
              " && requests[0].configuration.display_range === undefined");

        REQUIRE(QMetaObject::invokeMethod(display, "clicked"));
        edit_lower("-100");
        REQUIRE(upper->setProperty("text", "10000"));
        REQUIRE(QMetaObject::invokeMethod(upper, "textEdited"));
        REQUIRE(QMetaObject::invokeMethod(editor, "finishEditing"));
        check("requests.length === 2 && JSON.stringify(requests[1].configuration.display_range) === '[0.25,0.751234567]'"
              " && JSON.stringify(requests[1].configuration.scalar_range) === '[-1,2]'");

        // 原始值域变化后可能留下旧范围，未编辑的可见上限仍保留原值。
        auto saved = f.engine.evaluate(R"JS(
            ranges.save(key, Object.assign({}, ranges.parameters(key), {displayLower:0.4, displayUpper:2}));
            requests = [];
        )JS");
        REQUIRE_FALSE(saved.isError());
        edit_lower("-1");
        REQUIRE(QMetaObject::invokeMethod(editor, "finishEditing"));
        check("requests.length === 1 && JSON.stringify(requests[0].configuration.display_range) === '[0.25,2]'");
    }
    SECTION("linked reset discards draft and restores both ranges")
    {
        edit_lower("0.3");
        REQUIRE(QMetaObject::invokeMethod(editor, "finishEditing"));
        f.engine.evaluate("requests = []");
        edit_lower("0.4");
        REQUIRE(QMetaObject::invokeMethod(reset, "clicked"));
        QCoreApplication::processEvents();
        check("requests.length === 1 && ranges.parameters(key).linked && !ranges.parameters(key).filtered"
              " && ranges.parameters(key).mappingLower === 0.25 && ranges.parameters(key).displayLower === 0.25");
    }
    SECTION("independent reset keeps the other range")
    {
        REQUIRE(QMetaObject::invokeMethod(link, "clicked"));
        edit_lower("0.3");
        REQUIRE(QMetaObject::invokeMethod(editor, "finishEditing"));
        REQUIRE(QMetaObject::invokeMethod(display, "clicked"));
        edit_lower("0.4");
        REQUIRE(QMetaObject::invokeMethod(editor, "finishEditing"));
        f.engine.evaluate("requests = []");
        REQUIRE(QMetaObject::invokeMethod(reset, "clicked"));
        check("requests.length === 1 && !ranges.parameters(key).linked && !ranges.parameters(key).filtered"
              " && ranges.parameters(key).mappingLower === 0.3 && ranges.parameters(key).displayLower === 0.25");
    }
    SECTION("explicit apply publishes only the final linked parameters")
    {
        // 联动时沿用当前编辑目标的输入规则，两个范围仍提交同一份值。
        edit_lower("-1");
        auto* apply = panel->findChild<QObject*>("attributeRenderApply");
        REQUIRE(apply);
        REQUIRE(QMetaObject::invokeMethod(apply, "clicked"));
        QCoreApplication::processEvents();
        check("requests.length === 1 && requests[0].configuration.scalar_range[0] === -1"
              " && requests[0].configuration.display_range[0] === -1");
    }
    SECTION("cancel saves parameters without applying and reapply restores them")
    {
        edit_lower("0.333333333333");
        auto* cancel = panel->findChild<QObject*>("attributeRenderCancel");
        REQUIRE(cancel);
        REQUIRE(QMetaObject::invokeMethod(cancel, "clicked"));
        QCoreApplication::processEvents();
        check("requests.length === 0 && cancellations.length === 1 && cancellations[0] === 7"
              " && !ranges.activeKeys['7'] && ranges.parameters(key).mappingLower === 0.333333333333");
        REQUIRE(QMetaObject::invokeMethod(panel.get(), "applySelectedAttribute"));
        check("requests.length === 1 && requests[0].configuration.display_range[0] === 0.333333333333");
    }
    SECTION("pending drag and late old gesture retain their captured property")
    {
        auto result = f.engine.evaluate(R"JS(
            editor.handleEditTarget = {key:key, display:false};
            editor.queueRange(0.3, 0.6);
            var other = ranges.ensure(8, 'value');
            panel.rangeMetadata = ranges.rangeInfo(8, 'value');
            panel.selectedKey = other;
            editor.queueRange(0.4, 0.5);
        )JS");
        REQUIRE_FALSE(result.isError());
        QCoreApplication::processEvents();
        check("requests.length === 1 && requests[0].component === 7 && ranges.parameters(key).mappingLower === 0.3"
              " && ranges.parameters(other).mappingLower === 10 && ranges.parameters(other).mappingUpper === 20");
    }
    SECTION("multicomponent optional mapping retains precise endpoints")
    {
        auto value = f.engine.evaluate(R"JS(
            ranges.renderWindow.scalarRangeInfo = function() {return [];};
            var vector = ranges.ensure(7, 'vector');
            panel.rangeMetadata = ranges.rangeInfo(7, 'vector');
            panel.selectedKey = vector;
        )JS");
        REQUIRE_FALSE(value.isError());
        edit_lower("100.123456789");
        REQUIRE(QMetaObject::invokeMethod(editor, "finishEditing"));
        check("ranges.parameters(vector).mappingLower === 100.123456789 && ranges.parameters(vector).mappingUpper === null"
              " && requests.length === 0");
        auto* upper = panel->findChild<QObject*>("scalarRangeUpper");
        REQUIRE(upper);
        REQUIRE(upper->setProperty("text", "200.987654321"));
        REQUIRE(QMetaObject::invokeMethod(upper, "textEdited"));
        REQUIRE(QMetaObject::invokeMethod(editor, "finishEditing"));
        check("ranges.apply(vector) && requests.length === 1 && requests[0].configuration.scalar_range[0] === 100.123456789"
              " && requests[0].configuration.scalar_range[1] === 200.987654321 && !('display_range' in requests[0].configuration)");
        CHECK_FALSE(link->property("enabled").toBool());
        CHECK_FALSE(editor->property("displayMode").toBool());
    }
    SECTION("metadata refresh preserves draft and reset uses the latest original range")
    {
        edit_lower("0.333333333333");
        auto value = f.engine.evaluate(R"JS(
            ranges.renderWindow.scalarRangeInfo = function() {return [-5, 5];};
            panel.rangeMetadata = ranges.rangeInfo(7, 'value');
            ranges.ensure(7, 'value', panel.rangeMetadata);
        )JS");
        REQUIRE_FALSE(value.isError());
        CHECK(lower->property("text").toString() == "0.333333333333");
        REQUIRE(QMetaObject::invokeMethod(editor, "finishEditing"));
        check("requests.length === 1 && ranges.parameters(key).mappingLower === 0.333333333333"
              " && ranges.parameters(key).mappingUpper === 0.751234567");
        f.engine.evaluate("requests = []");
        REQUIRE(QMetaObject::invokeMethod(reset, "clicked"));
        check("requests.length === 1 && ranges.parameters(key).mappingLower === -5 && ranges.parameters(key).mappingUpper === 5"
              " && ranges.parameters(key).displayLower === -5 && !ranges.parameters(key).filtered");
    }
    SECTION("unlink merges the final draft once")
    {
        SECTION("color mapping draft") { }
        SECTION("visible cells draft")
        {
            auto* display = panel->findChild<QObject*>("scalarDisplayMode");
            REQUIRE(display);
            REQUIRE(QMetaObject::invokeMethod(display, "clicked"));
        }
        // 触发生产输入框和按钮的处理链，不直接构造草稿，也不创建或显示窗口。
        REQUIRE(lower->setProperty("text", "0.333333333333"));
        REQUIRE(QMetaObject::invokeMethod(lower, "textEdited"));
        REQUIRE(QMetaObject::invokeMethod(link, "clicked"));
        QCoreApplication::processEvents();
        auto result = f.engine.evaluate(R"JS(
            var state = ranges.parameters(key);
            var config = requests.length === 1 ? requests[0].configuration : null;
            !state.linked && !panel.currentRange.linked && requests.length === 1
                && requests[0].component === 7 && requests[0].attribute === 'value' && requests[0].mode === 1
                && config.scalar_range[0] === 0.333333333333 && config.display_range[0] === 0.333333333333
                && config.scalar_range[1] === 0.751234567 && config.display_range[1] === 0.751234567;
        )JS");
        INFO(result.toString().toStdString());
        REQUIRE_FALSE(result.isError());
        CHECK(result.toBool());
    }
    auto* panel_item = qobject_cast<QQuickItem*>(panel.get());
    REQUIRE(panel_item);
    CHECK(panel_item->window() == nullptr);
}

// 使用实际编辑器验证原始分布的横轴与滑条跨度无关。
TEST_CASE("Actual scalar histogram fills its plot and centers a constant", "[QML][scalar-range][histogram][no-window]")
{
    application();
    QmlFixture f;
    bool constant = false;
    int bin_count = 32;
    bool precise_hover = false;
    bool extreme = false;
    SECTION("original distribution remains readable with a wide saved mapping") { }
    SECTION("a single nonconstant bin still fills the plot") { bin_count = 1; }
    SECTION("constant is drawn as a single centered column") { constant = true; }
    SECTION("click reveals the exact range until hovering another bin") { precise_hover = true; }
    SECTION("opposite finite extremes have finite plot coordinates") { extreme = true; }
    QVariantList edges, counts;
    if (constant) {
        edges = { -7.12345, -7.12345 };
        counts = { 5 };
    } else if (precise_hover) {
        edges = { 0.11645625, 0.119928125, 0.1234 };
        counts = { 1, 3 };
    } else if (extreme) {
        const double largest = std::numeric_limits<double>::max();
        edges = { -largest, 0.0, largest };
        counts = { 1, 1 };
    } else {
        for (int i = 0; i < bin_count; ++i) {
            edges.append(static_cast<double>(i) / bin_count);
            counts.append(1);
        }
        edges.append(1.0);
    }
    const QVariantMap histogram { { "edges", edges }, { "counts", counts } };
    const QVariantMap parameters { { "mappingLower", 0.0 }, { "mappingUpper", 10000.0 } };
    const QVariantMap metadata { { "valid", true }, { "rangeAvailable", true },
        { "minimum", edges.front() }, { "maximum", edges.back() } };
    auto editor = load(f.engine, "ScalarRangeEditor.qml", { { "parameters", parameters }, { "metadata", metadata }, { "histogramData", histogram }, { "displayMode", false }, { "width", 320.0 } });
    auto* item = qobject_cast<QQuickItem*>(editor.get());
    REQUIRE(item);
    item->setHeight(item->implicitHeight());
    item->ensurePolished();
    pumpEvents();
    auto* plot = editor->findChild<QQuickItem*>("scalarHistogramPlot");
    REQUIRE(plot);
    REQUIRE(plot->width() > 200);
    REQUIRE_FALSE(plot->childItems().isEmpty());
    auto* bars = plot->childItems().front();
    f.engine.globalObject().setProperty("editor", f.engine.newQObject(editor.get()));
    if (constant) {
        CHECK(bars->width() == 8);
        CHECK(bars->x() + bars->width() / 2 == plot->width() / 2);
        auto hover = f.engine.evaluate(R"JS(editor.histogramBinText(0, true) === '区间：[-7.12345, -7.12345]\n数量：5')JS");
        REQUIRE_FALSE(hover.isError());
        CHECK(hover.toBool());
    } else {
        CHECK(editor->property("sliderMaximum").toDouble() == (extreme ? std::numeric_limits<double>::max() : 10000.0));
        CHECK(bars->width() == plot->width());
        auto* first_bar = bars->childItems().front();
        CHECK(first_bar->width() >= 5);
        CHECK(first_bar->height() > 0);
        if (precise_hover) {
            CHECK(editor->findChild<QObject*>("scalarOriginalUpper")->property("text").toString() == "0.123");
            auto hover = f.engine.evaluate(R"JS(
                editor.histogramBinAt(editor.histogramEdgePosition(1) - 0.001) === 0
                && editor.histogramBinAt(editor.histogramEdgePosition(1) + 0.001) === 1
                && editor.histogramBinAt(1) === 1
                && editor.histogramBinText(0).startsWith('区间：0.1165–0.1199\n数量：1')
            )JS");
            REQUIRE_FALSE(hover.isError());
            CHECK(hover.toBool());

            // 向隐藏窗口投递真实指针事件，验证点击当前箱及切换悬停目标。
            QQuickWindow host;
            item->setParentItem(host.contentItem());
            auto detach = qScopeGuard([&] { item->setParentItem(nullptr); });
            host.resize(320, static_cast<int>(std::ceil(item->height())));
            auto send_mouse = [&](QEvent::Type type, double fraction) {
                const auto pos = bars->mapToScene(QPointF(bars->width() * fraction, bars->height() / 2));
                const auto button = type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton;
                const auto buttons = type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton;
                QMouseEvent event(type, pos, host.mapToGlobal(pos.toPoint()), button, buttons, Qt::NoModifier);
                QCoreApplication::sendEvent(&host, &event);
                pumpEvents();
                return bars->property("hoverText").toString();
            };
            const auto compact = QStringLiteral("区间：0.1199–0.1234\n数量：3");
            const auto exact = QStringLiteral("区间：[0.119928125, 0.1234]\n数量：3");
            CHECK(send_mouse(QEvent::MouseMove, 0.75) == compact);
            send_mouse(QEvent::MouseButtonPress, 0.75);
            CHECK(send_mouse(QEvent::MouseButtonRelease, 0.75) == exact);
            CHECK(send_mouse(QEvent::MouseMove, 0.76) == exact);
            CHECK(send_mouse(QEvent::MouseMove, 0.25).startsWith(QStringLiteral("区间：0.1165–0.1199")));
            CHECK(send_mouse(QEvent::MouseMove, 0.75) == compact);
        }
        if (extreme)
            CHECK(std::abs(first_bar->width() / bars->width() - 0.45) < 1e-12);
    }
    CHECK(item->window() == nullptr);
}

TEST_CASE("Scalar UI skips unrenderable named attributes and applies the matching face range", "[QML][scalar-range][no-window]")
{
    application();
    ModelLayer model;
    auto component = std::make_unique<ComponentData>();
    component->mesh = std::make_unique<MeshData>();
    auto& mesh = *component->mesh;
    mesh.vertex_positions_ = { { 0, 0, 0 }, { 1, 0, 0 }, { 1, 1, 0 }, { 0, 1, 0 } };
    mesh.vertex_count_ = 4;
    mesh.face_vertices_ = { 0, 1, 2, 0, 2, 3 };
    mesh.face_vertices_offset_ = { 0, 3, 6 };
    mesh.face_attributes_["value"] = { 0.25, 0.75 };
    mesh.vertex_attributes_["value"] = { };
    SECTION("empty point attribute") { }
    SECTION("point attribute length does not match the point count")
    {
        mesh.vertex_attributes_["value"] = { 1.0 };
    }
    ComponentDatas components;
    components.push_back(std::move(component));
    const auto model_id = model.addModel("scalar lookup", std::move(components));
    const auto component_id = model.modelById(model_id)->componentIds().front();
    session::SessionQuery source_query(model);
    QModelQuery query(&source_query);
    const auto catalog = query.getComponentAttriInfo(component_id);
    REQUIRE(catalog.size() == 2);
    CHECK(catalog[0].toMap().value("componentCount").toInt() == 0);
    CHECK(catalog[1].toMap().value("componentCount").toInt() == 1);
    // 无需创建渲染窗口即可从模型查询统计；显示筛选不能改变原始分布。
    const auto histogram = query.scalarHistogramInfo(component_id, "value");
    const auto counts = histogram.value("counts").toList();
    REQUIRE(counts.size() == 32);
    CHECK(counts.front().toLongLong() == 1);
    CHECK(counts.back().toLongLong() == 1);
    const auto boundaries = histogram.value("edges").toList();
    REQUIRE(boundaries.size() == 33);
    CHECK(boundaries.front().toDouble() == 0.25);
    CHECK(boundaries.back().toDouble() == 0.75);
    CHECK(query.scalarHistogramInfo(component_id, "missing").isEmpty());
    QRenderWindow viewport;
    const auto data = query.getMeshDataByComponent(component_id);
    REQUIRE(data);
    viewport.loadMeshData(component_id, *data);
    QQmlEngine engine;
    auto ranges = load(engine, "ScalarRangeState.qml", { { "query", QVariant::fromValue(&query) }, { "renderWindow", QVariant::fromValue(&viewport) } });
    engine.globalObject().setProperty("ranges", engine.newQObject(ranges.get()));
    engine.globalObject().setProperty("componentId", component_id);
    // 真实目录、界面能力和参数入口保持一致；只验证接受配置，不创建渲染场景。
    auto applied = engine.evaluate(R"JS(
        var metadata = ranges.rangeInfo(componentId, 'value');
        var key = ranges.ensure(componentId, 'value');
        ranges.save(key, Object.assign({}, ranges.parameters(key), {
            displayLower:0.5, displayUpper:1, filtered:true
        }));
        var config = ranges.configuration(key);
        metadata.rangeAvailable && metadata.minimum === 0.25 && metadata.maximum === 0.75
            && ranges.attributeInfo(componentId, 'value').attrType === 2
            && JSON.stringify(config.display_range) === '[0.5,1]'
            && ranges.renderWindow.setAttriMode(componentId, 'value', 1, config);
    )JS");
    INFO(applied.toString().toStdString());
    REQUIRE_FALSE(applied.isError());
    REQUIRE(applied.toBool());

    CHECK(query.scalarHistogramInfo(component_id, "value") == histogram);
    CHECK(viewport.window() == nullptr);
}

TEST_CASE("Quality result activates its component and opens the attribute render panel", "[QML][quality-display]")
{
    application();
    QmlFixture f;
    dock::init(&f.engine);
    auto* viewport = f.viewport->findChild<QRenderWindow*>();
    REQUIRE(viewport);
    auto ranges = load(f.engine, "ScalarRangeState.qml", {
        { "query", QVariant::fromValue(f.manager->getModelQuery()) },
        { "renderWindow", QVariant::fromValue(viewport) },
    });
    auto* registry = f.app->property("registry").value<QObject*>();
    REQUIRE(registry);
    REQUIRE(registry->setProperty("scalarRanges", QVariant::fromValue(ranges.get())));

    // 将属性渲染面板作为隐藏标签页加入已有面板的分组。
    QQmlComponent layout(&f.engine);
    layout.setData(R"QML(
        import QtQuick
        import PreCess.Docking as Docking

        Docking.DockHost {
            id: host
            width: 600
            height: 460
            Docking.DockPanel {
                id: otherDock
                uniqueName: "other"
                Item { anchors.fill: parent }
            }
            Docking.DockPanel {
                id: renderDock
                uniqueName: "qualityAttribute"
                objectName: "qualityAttributeDock"
                AttributeRenderPanel {
                    objectName: "qualityAttributes"
                    anchors.fill: parent
                    onShowRequested: renderDock.showPanel(true)
                }
            }
            Component.onCompleted: host.placePanel(otherDock, Docking.Tokens.DockEdge.Bottom, null, Qt.size(0, 300))

            // 用公开的布局恢复入口配置两个同组标签页。
            function restoreGroupedLayout(): bool {
                const saved = JSON.parse(host.saveLayout())
                const group = saved.main.children.find(entry => entry.node.active === otherDock.uniqueName).node
                group.panels.push({ name: renderDock.uniqueName, shown: false })
                return host.restoreLayout(JSON.stringify(saved))
            }
        }
    )QML", QUrl("qrc:/undo-ui/QualityDisplayTest.qml"));
    INFO(layout.errorString().toStdString());
    QQuickWindow window;
    std::unique_ptr<QObject> host(layout.create());
    auto* host_item = qobject_cast<QQuickItem*>(host.get());
    REQUIRE(host_item);
    window.resize(host_item->size().toSize());
    host_item->setParentItem(window.contentItem());
    window.show();
    auto* attribute_dock = host->findChild<QObject*>("qualityAttributeDock");
    auto* panel = host->findChild<QQuickItem*>("qualityAttributes");
    REQUIRE(attribute_dock);
    REQUIRE(panel);
    bool group_restored = false;
    REQUIRE(QMetaObject::invokeMethod(host.get(), "restoreGroupedLayout", Q_RETURN_ARG(bool, group_restored)));
    REQUIRE(group_restored);
    REQUIRE_FALSE(attribute_dock->property("shown").toBool());
    REQUIRE_FALSE(panel->isVisible());

    auto& model = *f.manager->getModelManager();
    model.setUndoRecorder(nullptr);
    ComponentDatas previous_components;
    previous_components.push_back(std::make_unique<ComponentData>());
    const auto previous_model_id = model.addModel("previous", std::move(previous_components));
    const auto previous_id = model.modelById(previous_model_id)->componentIds().front();
    REQUIRE(f.selection_state->setProperty("activeModelId", previous_model_id));
    REQUIRE(f.selection_state->setProperty("activeComponentId", previous_id));

    auto target = std::make_unique<ComponentData>();
    target->mesh = std::make_unique<MeshData>();
    auto& mesh = *target->mesh;
    mesh.vertex_positions_ = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 } };
    mesh.vertex_count_ = 3;
    mesh.face_vertices_ = { 0, 1, 2 };
    mesh.face_vertices_offset_ = { 0, 3 };
    // 让第一个结果位于属性列表的尾部，验证选中时会滚动到可见范围。
    for (int i = 0; i < 20; ++i)
        mesh.face_attributes_["f_result_" + std::to_string(i) + "_1"] = { 0.0 };
    mesh.face_attributes_["f_scaled_jacobian_1"] = { 0.8 };
    ComponentDatas target_components;
    target_components.push_back(std::make_unique<ComponentData>());
    target_components.push_back(std::move(target));
    const auto target_model_id = model.addModel("target", std::move(target_components));
    const auto target_id = model.modelById(target_model_id)->componentIds().back();
    auto* tree_model = f.tree->findChild<TreeModel*>();
    auto* tree_view = f.tree->findChild<QObject*>("objectTreeView");
    REQUIRE(tree_model);
    REQUIRE(tree_view);
    REQUIRE_FALSE(tree_model->findIndexByNodeId(target_id, 1).isValid());

    auto* feature = f.manager->getFeatureSystemAdaptor();
    feature->notifyScalarAttributeDisplayRequested(target_id, "missing");
    pumpEvents();
    CHECK_FALSE(attribute_dock->property("shown").toBool());
    CHECK(f.selection_state->property("activeComponentId").toInt() == previous_id);

    // 记录发送给真实视口的配置，并预置一个与原始值域不同的映射范围。
    f.engine.globalObject().setProperty("ranges", f.engine.newQObject(ranges.get()));
    f.engine.globalObject().setProperty("targetId", target_id);
    const auto setup = f.engine.evaluate(R"JS(
        var viewport = ranges.renderWindow, requests = [];
        ranges.renderWindow = {
            scalarRangeInfo: (id, name) => viewport.scalarRangeInfo(id, name),
            cancelComponentAttri: id => viewport.cancelComponentAttri(id),
            setAttriMode: (id, name, mode, args) => {
                const accepted = viewport.setAttriMode(id, name, mode, args);
                requests.push([id, name, mode, args.scalar_range, accepted]);
                return accepted;
            }
        };
        var name = "f_scaled_jacobian_1", key = ranges.ensure(targetId, name);
        ranges.save(key, Object.assign({}, ranges.parameters(key), {mappingLower: -2, mappingUpper: 3}));
    )JS");
    REQUIRE_FALSE(setup.isError());
    REQUIRE(setup.toBool());

    feature->notifyScalarAttributeDisplayRequested(target_id, "f_scaled_jacobian_1");
    pumpEvents();
    auto* selection = tree_view->property("selectionModel").value<QItemSelectionModel*>();
    REQUIRE(selection);
    const auto target_index = tree_model->findIndexByNodeId(target_id, 1);
    REQUIRE(target_index.isValid());
    CHECK(selection->isSelected(target_index));
    CHECK(f.selection_state->property("activeModelId").toInt() == target_model_id);
    CHECK(f.selection_state->property("activeComponentId").toInt() == target_id);
    CHECK(attribute_dock->property("shown").toBool());
    CHECK(panel->isVisible());
    auto* attribute_list = panel->findChild<QQuickItem*>("attributeRenderList");
    auto* render_mode = panel->findChild<QObject*>("attributeRenderMode");
    REQUIRE(attribute_list);
    REQUIRE(render_mode);
    const auto selected_name = [&] {
        const int row = attribute_list->property("currentIndex").toInt();
        return panel->property("attributes").toList().value(row).toMap().value("name").toString();
    };
    const auto active_key = [&] {
        return ranges->property("activeKeys").value<QJSValue>().property(QString::number(target_id));
    };
    auto* outer_view = panel->findChild<QQuickItem*>("attributeRenderScroll");
    REQUIRE(outer_view);
    const auto row_visible_in = [&](QQuickItem* view) {
        const auto* row = attribute_list->property("currentItem").value<QQuickItem*>();
        if (!row || view->height() <= 0)
            return false;
        const qreal top = row->mapToItem(view, QPointF()).y();
        return top >= 0 && top + row->height() <= view->height();
    };
    const auto is_selected_row_visible = [&] { return row_visible_in(attribute_list) && row_visible_in(outer_view); };
    CHECK(f.engine.evaluate("JSON.stringify(requests) === JSON.stringify([[targetId, name, 1, [-2, 3], true]])").toBool());
    CHECK(selected_name() == "f_scaled_jacobian_1");
    CHECK(render_mode->property("currentIndex").toInt() == 1);
    CHECK(active_key().toString() == QString("[%1,\"f_scaled_jacobian_1\"]").arg(target_id));
    CHECK(waitForCondition(is_selected_row_visible));

    // 在同一组件生成目录里尚未出现的指标。
    auto target_component = model.getComponentOperator(target_id);
    REQUIRE(target_component);
    target_component->editableMesh(MeshEditKind::NonTopology).face_attributes_["f_edge_ratio_1"] = { 1.4 };
    model.flushNotifications();
    feature->notifyScalarAttributeDisplayRequested(target_id, "f_edge_ratio_1");
    pumpEvents();
    CHECK(panel->isVisible());
    CHECK(selected_name() == "f_edge_ratio_1");
    CHECK(active_key().toString() == QString("[%1,\"f_edge_ratio_1\"]").arg(target_id));
    CHECK(waitForCondition(is_selected_row_visible));

    // 手动滚离选中行后再次计算同一指标，结果行仍需回到视野。
    const qreal list_bottom = attribute_list->property("contentHeight").toReal() - attribute_list->height();
    REQUIRE(attribute_list->setProperty("contentY", list_bottom));
    REQUIRE_FALSE(row_visible_in(attribute_list));
    feature->notifyScalarAttributeDisplayRequested(target_id, "f_edge_ratio_1");
    REQUIRE(waitForCondition(is_selected_row_visible));

    const qreal outer_bottom = outer_view->property("contentHeight").toReal() - outer_view->height();
    REQUIRE(outer_view->setProperty("contentY", outer_bottom));
    // 内层已经定位好时，结果行仍可能被外层裁切。
    REQUIRE(row_visible_in(attribute_list));
    REQUIRE_FALSE(row_visible_in(outer_view));
    feature->notifyScalarAttributeDisplayRequested(target_id, "f_edge_ratio_1");
    CHECK(waitForCondition(is_selected_row_visible));

    SECTION("cancel the automatically displayed attribute") {
        REQUIRE(f.app->setProperty("activeOperation", QVariant::fromValue(f.engine.newObject())));
        CHECK(active_key().isUndefined());
    }
    SECTION("preserve a subsequently applied attribute") {
        REQUIRE(f.engine.evaluate("ranges.showAttribute(targetId, name)").toBool());
        REQUIRE(f.app->setProperty("activeOperation", QVariant::fromValue(f.engine.newObject())));
        CHECK(active_key().toString() == QString("[%1,\"f_scaled_jacobian_1\"]").arg(target_id));
    }
    CHECK(attribute_dock->property("shown").toBool());
}

TEST_CASE("Actual QML synchronizes reversed mesh and geometry visibility across tree refresh", "[QML][visibility]")
{
    application();
    QmlFixture f;
    auto& model = *f.manager->getModelManager();
    model.setUndoRecorder(nullptr);
    ComponentDatas components;
    auto component = std::make_unique<ComponentData>();
    component->mesh = std::make_unique<MeshData>();
    component->geometry = std::make_unique<GeometryData>();
    components.push_back(std::move(component));
    const Index model_id = model.addModel("visibility fixture", std::move(components));
    const Index component_id = model.modelById(model_id)->componentIds()[0];
    auto* tree = f.tree->findChild<TreeModel*>();
    auto* viewport = f.viewport->findChild<QQuickVTKItem*>();
    REQUIRE(tree);
    REQUIRE(viewport);
    REQUIRE(tree->refresh());

    for (auto [mesh_visible, geometry_visible] : { std::make_pair(true, false),
             std::make_pair(false, false), std::make_pair(false, true), std::make_pair(true, true) }) {
        // 触发实际视口信号，覆盖 CentralRenderArea 到 ObjectTree 的回传链路。
        REQUIRE(QMetaObject::invokeMethod(viewport, "componentVisibilityChanged",
            Q_ARG(Index, component_id), Q_ARG(bool, mesh_visible), Q_ARG(bool, geometry_visible)));
        for (int round = 0; round < 2; ++round) {
            const auto index = tree->findIndexByNodeId(component_id, 1);
            REQUIRE(index.isValid());
            CHECK(tree->data(index, TreeModel::IsVisibleRole).toBool() == (mesh_visible || geometry_visible));
            CHECK(tree->data(tree->parent(index), TreeModel::IsVisibleRole).toBool() == (mesh_visible || geometry_visible));
            REQUIRE(tree->rowCount(index) == 2);
            for (int i = 0; i < tree->rowCount(index); ++i) {
                const auto child = tree->index(i, 0, index);
                const bool is_mesh = tree->data(child, TreeModel::NodeTypeRole).toInt() == static_cast<int>(TreeNode::NodeType::Mesh);
                CHECK(tree->data(child, TreeModel::IsVisibleRole).toBool() == (is_mesh ? mesh_visible : geometry_visible));
            }
            // 树重建后仍需保留各子节点状态，不能退回统一的组件开关。
            REQUIRE(tree->refresh());
        }
    }
}

TEST_CASE("Actual QML keeps reported visibility when a subtype re-enters the tree", "[QML][visibility]")
{
    application();
    QmlFixture f;
    auto& model = *f.manager->getModelManager();
    model.setUndoRecorder(nullptr);
    ComponentDatas components;
    auto component = std::make_unique<ComponentData>();
    component->mesh = std::make_unique<MeshData>();
    component->geometry = std::make_unique<GeometryData>();
    components.push_back(std::move(component));
    const Index model_id = model.addModel("visibility restore", std::move(components));
    const Index component_id = model.modelById(model_id)->componentIds()[0];
    auto* tree = f.tree->findChild<TreeModel*>();
    auto* viewport = f.viewport->findChild<QQuickVTKItem*>();
    REQUIRE(tree);
    REQUIRE(viewport);
    REQUIRE(tree->refresh());

    const auto report = [&](bool mesh_visible, bool geometry_visible) {
        REQUIRE(QMetaObject::invokeMethod(viewport, "componentVisibilityChanged",
            Q_ARG(Index, component_id), Q_ARG(bool, mesh_visible), Q_ARG(bool, geometry_visible)));
    };
    const auto subtype_visible = [&](TreeNode::NodeType type) {
        const QModelIndex component_index = tree->findIndexByNodeId(component_id, 1);
        REQUIRE(component_index.isValid());
        for (int i = 0; i < tree->rowCount(component_index); ++i) {
            const QModelIndex child = tree->index(i, 0, component_index);
            if (tree->data(child, TreeModel::NodeTypeRole).toInt() == static_cast<int>(type))
                return tree->data(child, TreeModel::IsVisibleRole).toBool();
        }
        return false;
    };

    // 隐藏几何：完整二元结果一次应用。
    report(true, false);
    CHECK(subtype_visible(TreeNode::NodeType::Mesh));
    CHECK_FALSE(subtype_visible(TreeNode::NodeType::Geometry));

    // 删除网格并等待结构同步完成，树中只剩隐藏的几何。
    auto component_operator = model.getComponentOperator(component_id);
    REQUIRE(component_operator);
    component_operator->removeMesh();
    model.flushNotifications();
    REQUIRE(waitForCondition([&] {
        const QModelIndex idx = tree->findIndexByNodeId(component_id, 1);
        return idx.isValid() && !tree->data(idx, TreeModel::IsVisibleRole).toBool();
    }));
    CHECK_FALSE(tree->data(tree->findIndexByNodeId(component_id, 1), TreeModel::IsVisibleRole).toBool());

    // 撤销恢复：结构同步尚未执行时回传"网格可见、几何隐藏"，创建后不得被默认值覆盖。
    component_operator->replaceMesh(std::make_unique<MeshData>());
    model.flushNotifications();
    report(true, false);
    REQUIRE(waitForCondition([&] {
        const QModelIndex idx = tree->findIndexByNodeId(component_id, 1);
        if (!idx.isValid())
            return false;
        for (int i = 0; i < tree->rowCount(idx); ++i) {
            const QModelIndex child = tree->index(i, 0, idx);
            if (tree->data(child, TreeModel::NodeTypeRole).toInt() == static_cast<int>(TreeNode::NodeType::Mesh))
                return tree->data(child, TreeModel::IsVisibleRole).toBool();
        }
        return false;
    }));

    CHECK(subtype_visible(TreeNode::NodeType::Mesh));
    CHECK_FALSE(subtype_visible(TreeNode::NodeType::Geometry));
    CHECK(tree->data(tree->findIndexByNodeId(component_id, 1), TreeModel::IsVisibleRole).toBool());
}

TEST_CASE("Actual QML applies hidden state reported before a component enters the tree", "[QML][visibility]")
{
    application();
    QmlFixture f;
    auto& model = *f.manager->getModelManager();
    model.setUndoRecorder(nullptr);
    ComponentDatas components;
    components.push_back(std::make_unique<ComponentData>());
    const Index model_id = model.addModel("pending component", std::move(components));
    auto* tree = f.tree->findChild<TreeModel*>();
    REQUIRE(tree);
    REQUIRE(tree->refresh());

    // 组件已存在于模型与视口，但合并刷新尚未把它加入对象树。
    auto model_operator = model.getModelOperator(model_id);
    REQUIRE(model_operator);
    auto created = std::make_unique<ComponentData>();
    created->geometry = std::make_unique<GeometryData>();
    const Index component_id = model_operator->addGeometryComponent(std::move(created));
    REQUIRE_FALSE(tree->findIndexByNodeId(component_id, 1).isValid());

    REQUIRE(QMetaObject::invokeMethod(f.tree.get(), "hideAllNodes"));
    REQUIRE(waitForCondition([&] {
        const QModelIndex idx = tree->findIndexByNodeId(component_id, 1);
        return idx.isValid() && !tree->data(idx, TreeModel::IsVisibleRole).toBool();
    }));

    const QModelIndex component_index = tree->findIndexByNodeId(component_id, 1);
    REQUIRE(component_index.isValid());
    CHECK_FALSE(tree->data(component_index, TreeModel::IsVisibleRole).toBool());
    REQUIRE(tree->rowCount(component_index) == 1);
    CHECK_FALSE(tree->data(tree->index(0, 0, component_index), TreeModel::IsVisibleRole).toBool());
}

TEST_CASE("Actual QML refreshes component tri-state when one subtype changes", "[QML][visibility]")
{
    application();
    QmlFixture f;
    auto& model = *f.manager->getModelManager();
    model.setUndoRecorder(nullptr);
    ComponentDatas components;
    auto component = std::make_unique<ComponentData>();
    component->mesh = std::make_unique<MeshData>();
    component->geometry = std::make_unique<GeometryData>();
    component->geometry->setRootShape(GeometryBuilder::makeBox(0.0, 0.0, 0.0, 1.0, 1.0, 1.0));
    components.push_back(std::move(component));
    const Index model_id = model.addModel("tri-state fixture", std::move(components));
    const Index component_id = model.modelById(model_id)->componentIds().front();

    auto* tree = f.tree->findChild<TreeModel*>();
    auto* viewport = f.viewport->findChild<QRenderWindow*>();
    REQUIRE(tree);
    REQUIRE(viewport);
    REQUIRE(tree->refresh());
    viewport->onComponentChanged(component_id);

    const QModelIndex component_index = tree->findIndexByNodeId(component_id, 1);
    REQUIRE(component_index.isValid());
    int visibility_updates = 0;
    QObject::connect(tree, &QAbstractItemModel::dataChanged, tree,
        [&](const QModelIndex& first, const QModelIndex&, const QList<int>& roles) {
            if (first == component_index && roles.contains(TreeModel::VisibilityStateRole))
                ++visibility_updates;
        });

    // 只隐藏几何：组件布尔显隐仍为可见，但三态必须变为部分显示并通知组件行。
    viewport->setGeometryVisibility(component_id, false);
    CHECK(tree->data(component_index, TreeModel::IsVisibleRole).toBool());
    CHECK(tree->data(component_index, TreeModel::VisibilityStateRole).toInt() == Qt::PartiallyChecked);
    CHECK(visibility_updates >= 1);
}

TEST_CASE("Actual QML keeps all show/hide state consistent across repeated toggles", "[QML][visibility]")
{
    application();
    QmlFixture f;
    auto& model = *f.manager->getModelManager();
    model.setUndoRecorder(nullptr);

    ComponentDatas components;
    auto mesh_geometry = std::make_unique<ComponentData>();
    mesh_geometry->mesh = std::make_unique<MeshData>();
    mesh_geometry->geometry = std::make_unique<GeometryData>();
    mesh_geometry->geometry->setRootShape(GeometryBuilder::makeBox(0.0, 0.0, 0.0, 1.0, 1.0, 1.0));
    components.push_back(std::move(mesh_geometry));

    auto geometry_only = std::make_unique<ComponentData>();
    geometry_only->geometry = std::make_unique<GeometryData>();
    geometry_only->geometry->setRootShape(GeometryBuilder::makeBox(2.0, 0.0, 0.0, 1.0, 1.0, 1.0));
    components.push_back(std::move(geometry_only));

    auto mesh_only = std::make_unique<ComponentData>();
    mesh_only->mesh = std::make_unique<MeshData>();
    components.push_back(std::move(mesh_only));

    const Index model_id = model.addModel("toggle fixture", std::move(components));
    const auto component_ids = model.modelById(model_id)->componentIds();
    REQUIRE(component_ids.size() == 3);

    auto* tree = f.tree->findChild<TreeModel*>();
    auto* viewport = f.viewport->findChild<QRenderWindow*>();
    REQUIRE(tree);
    REQUIRE(viewport);
    REQUIRE(tree->refresh());
    for (Index component_id : component_ids)
        viewport->onComponentChanged(component_id);

    std::map<Index, std::pair<bool, bool>> last;
    QObject::connect(viewport, &QRenderWindow::componentVisibilityChanged, viewport,
        [&last](Index component_id, bool mesh_visible, bool geometry_visible) {
            last[component_id] = { mesh_visible, geometry_visible };
        });

    const auto check_state = [&](bool visible) {
        const QModelIndex model_index = tree->findIndexByNodeId(model_id, 0);
        REQUIRE(model_index.isValid());
        CHECK(tree->data(model_index, TreeModel::IsVisibleRole).toBool() == visible);
        CHECK(tree->data(model_index, TreeModel::VisibilityStateRole).toInt()
            == (visible ? Qt::Checked : Qt::Unchecked));
        for (Index component_id : component_ids) {
            const QModelIndex component_index = tree->findIndexByNodeId(component_id, 1);
            REQUIRE(component_index.isValid());
            CHECK(tree->data(component_index, TreeModel::IsVisibleRole).toBool() == visible);
            CHECK(tree->data(component_index, TreeModel::VisibilityStateRole).toInt()
                == (visible ? Qt::Checked : Qt::Unchecked));
            const ComponentData* component = model.findComponent(component_id);
            REQUIRE(component);
            REQUIRE(last.contains(component_id));
            CHECK(last.at(component_id)
                == std::make_pair(static_cast<bool>(component->mesh) && visible,
                                  static_cast<bool>(component->geometry) && visible));
        }
    };

    for (int cycle = 0; cycle < 4; ++cycle) {
        REQUIRE(QMetaObject::invokeMethod(f.tree.get(), "hideAllNodes"));
        pumpEvents();
        check_state(false);
        REQUIRE(QMetaObject::invokeMethod(f.tree.get(), "showAllNodes"));
        pumpEvents();
        check_state(true);
    }
}

//! @brief QML 只验证真实入口的目标范围；隐藏面恢复由视口及数据管线测试覆盖。
TEST_CASE("Actual QML visibility entries dispatch to the intended components", "[QML][visibility]")
{
    application();
    QmlFixture f;
    auto& model = *f.manager->getModelManager();
    model.setUndoRecorder(nullptr);
    const auto add_model = [&](int component_count) {
        ComponentDatas components;
        for (int i = 0; i < component_count; ++i) {
            auto component = std::make_unique<ComponentData>();
            component->mesh = std::make_unique<MeshData>();
            components.push_back(std::move(component));
        }
        return model.addModel("visibility fixture", std::move(components));
    };
    const Index model_id = add_model(2);
    const Index other_model_id = add_model(1);
    const auto component_ids = model.modelById(model_id)->componentIds();
    const Index id = component_ids[0];
    const Index second_id = component_ids[1];
    const Index other_id = model.modelById(other_model_id)->componentIds()[0];
    auto* tree = f.tree->findChild<TreeModel*>();
    auto* viewport = f.viewport->findChild<QRenderWindow*>();
    REQUIRE(tree);
    REQUIRE(viewport);
    REQUIRE(tree->refresh());
    // 只建立 GUI 显隐状态；视口不挂入窗口，因此不会创建 VTK/OpenGL 场景。
    for (Index component_id : { id, second_id, other_id }) {
        auto data = f.manager->getModelQuery()->getMeshDataByComponent(component_id);
        REQUIRE(data);
        viewport->loadMeshData(component_id, *data);
        viewport->setMeshVisibility(component_id, false);
    }
    REQUIRE(viewport->window() == nullptr);
    std::map<Index, std::pair<bool, bool>> notifications;
    QObject::connect(viewport, &QRenderWindow::componentVisibilityChanged, viewport,
                     [&notifications](Index component_id, bool mesh_visible, bool geometry_visible) {
                         notifications[component_id] = { mesh_visible, geometry_visible };
                     });
    int show_depth = -1;
    bool show_scene = false;
    SECTION("object tree toolbar")
    {
        show_scene = true;
        REQUIRE(QMetaObject::invokeMethod(f.tree.get(), "showAllNodes"));
    }
    SECTION("viewport context menu")
    {
        show_scene = true;
        auto* menu = f.viewport->findChild<QObject*>("viewportVisibilityMenu");
        REQUIRE(menu);
        QObject* show_all = nullptr;
        for (auto* item : menu->findChildren<QObject*>()) {
            if (item->property("shown").isValid() && item->property("text").toString() == "全部显示")
                show_all = item;
        }
        REQUIRE(show_all);
        REQUIRE(QMetaObject::invokeMethod(show_all, "triggered"));
    }
    SECTION("object tree component show") { show_depth = 1; }
    SECTION("object tree mesh show") { show_depth = 2; }
    SECTION("object tree model show") { show_depth = 0; }
    const bool show_model = show_depth == 0;
    if (show_depth >= 0) {
        // 软件场景图仅布局对象树，保留真实菜单的创建、可见性和触发接线检查。
        QQuickWindow host;
        host.resize(300, 600);
        auto* tree_page = qobject_cast<QQuickItem*>(f.tree.get());
        REQUIRE(tree_page);
        tree_page->setParentItem(host.contentItem());
        tree_page->setSize(QSizeF(300, 600));
        const auto cleanup = qScopeGuard([&] {
            host.hide();
            tree_page->setParentItem(nullptr);
        });
        host.show();
        QCoreApplication::processEvents();
        auto* tree_view = f.tree->findChild<QObject*>("objectTreeView");
        REQUIRE(tree_view);
        REQUIRE(QMetaObject::invokeMethod(tree_view, "expandRecursively", Q_ARG(int, -1), Q_ARG(int, -1)));
        REQUIRE(QMetaObject::invokeMethod(tree_view, "forceLayout"));
        auto node_index = tree->findIndexByNodeId(id, 1);
        if (show_model)
            node_index = node_index.parent();
        else if (show_depth == 2)
            node_index = tree->index(0, 0, node_index);
        auto* selection_model = tree_view->property("selectionModel").value<QItemSelectionModel*>();
        REQUIRE(selection_model);
        selection_model->setCurrentIndex(node_index, QItemSelectionModel::ClearAndSelect);
        QQuickItem* delegate = nullptr;
        REQUIRE(QMetaObject::invokeMethod(tree_view, "itemAtIndex",
            Q_RETURN_ARG(QQuickItem*, delegate), Q_ARG(QModelIndex, node_index)));
        REQUIRE(delegate);
        clickItem(host, *delegate, Qt::RightButton);
        auto* menu = f.tree->findChild<QObject*>("objectTreeNodeMenu");
        REQUIRE(menu);
        REQUIRE(menu->property("visible").toBool());
        auto* show = findMenuItem(*f.tree, *menu, QStringLiteral("显示"));
        REQUIRE(show);
        CHECK(show->property("visible").toBool());
        CHECK(show->property("height").toDouble() > 0);
        REQUIRE(QMetaObject::invokeMethod(show, "triggered"));
        REQUIRE(QMetaObject::invokeMethod(menu, "close"));
    }
    const auto check_visibility = [&](Index component_id, bool expected) {
        const auto index = tree->findIndexByNodeId(component_id, 1);
        CHECK(tree->data(index, TreeModel::IsVisibleRole).toBool() == expected);
        CHECK(notifications.contains(component_id) == expected);
        if (expected)
            CHECK(notifications.at(component_id) == std::make_pair(true, false));
    };
    check_visibility(id, true);
    check_visibility(second_id, show_scene || show_model);
    check_visibility(other_id, show_scene);
    REQUIRE(viewport->window() == nullptr);
    if (show_scene) {
        notifications.clear();
        REQUIRE(QMetaObject::invokeMethod(f.tree.get(), "reverseDisplayed"));
        REQUIRE(notifications.size() == 3);
        for (const auto& [component_id, visibility] : notifications) {
            CHECK(visibility == std::make_pair(false, false));
            CHECK_FALSE(tree->data(tree->findIndexByNodeId(component_id, 1), TreeModel::IsVisibleRole).toBool());
        }
    }
}

TEST_CASE("Actual QML aligns face and component visibility menu entries", "[QML][visibility]")
{
    application();
    QmlFixture f;
    auto* menu = f.viewport->findChild<QObject*>("viewportVisibilityMenu");
    REQUIRE(menu);
    std::map<QString, QObject*> items;
    for (auto* item : menu->findChildren<QObject*>()) {
        if (item->property("shown").isValid()) {
            const auto text = item->property("text").toString();
            REQUIRE(items.count(text) == 0);
            items[text] = item;
        }
    }
    REQUIRE(items.size() == 6);
    for (const auto& mode : { QString("Face"), QString("Component") }) {
        f.selection_state->setProperty("selectMode", mode);
        for (bool has_picks : { false, true }) {
            // 传入真实 QSelection，覆盖 C++ 选择快照到 QML 菜单的判断路径。
            auto data = std::make_unique<Selection>();
            data->type = mode == "Face" ? ElementEnum::Face : ElementEnum::Component;
            data->component_id = 7;
            if (has_picks)
                data->ids = { 0, 1 };
            QSelection selection(std::move(data));
            REQUIRE(QMetaObject::invokeMethod(menu, "refreshSelection",
                Q_ARG(QVariant, QVariant::fromValue(&selection))));
            CHECK(menu->property("hasPicks").toBool() == has_picks);
            for (const auto& text : { QString("隐藏"), QString("显示"), QString("隔离") })
                CHECK(items.at(text)->property("shown").toBool() == has_picks);
            for (const auto& text : { QString("全部隐藏"), QString("全部显示") })
                CHECK(items.at(text)->property("shown").toBool() == !has_picks);
            CHECK(items.at("反转显示")->property("shown").toBool());
        }
    }
    // 尚未取得选择快照时也应恢复全局操作，不能保留上次菜单的选择状态。
    f.selection_state->setProperty("selectMode", "Face");
    REQUIRE(QMetaObject::invokeMethod(menu, "refreshSelection",
        Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(nullptr)))));
    CHECK_FALSE(menu->property("hasPicks").toBool());
    for (const auto& text : { QString("隐藏"), QString("显示"), QString("隔离") })
        CHECK_FALSE(items.at(text)->property("shown").toBool());
}

TEST_CASE("Actual QML follows successful deletion notifications and preserves selection on refusal", "[QML][undo]")
{
    application();
    QmlFixture f;
    auto* manager = f.manager;
    auto* selection_state = f.selection_state;
    auto& tree = f.tree;
    auto& model = *manager->getModelManager();
    auto* tree_model = tree->findChild<TreeModel*>();
    REQUIRE(tree_model);
    model.setUndoRecorder(nullptr);
    ComponentDatas components;
    components.push_back(std::make_unique<ComponentData>());
    components.push_back(std::make_unique<ComponentData>());
    components.push_back(std::make_unique<ComponentData>());
    const Index mid = model.addModel("fixture", std::move(components));
    const Index cid = model.modelById(mid)->componentIds()[0];
    const Index remaining_cid = model.modelById(mid)->componentIds()[1];
    const Index other_cid = model.modelById(mid)->componentIds()[2];
    selection_state->setProperty("activeModelId", mid);
    selection_state->setProperty("activeComponentId", cid);
    auto operation = model.beginWriteOperation(false);
    for (int depth = 0; depth < 2; ++depth) {
        const QVariantMap target {
            { "nodeId", depth == 0 ? mid : cid },
            { "nodeType", static_cast<int>(depth == 0 ? TreeNode::NodeType::Model : TreeNode::NodeType::Component) },
        };
        REQUIRE(QMetaObject::invokeMethod(tree.get(), "deleteNode", Q_ARG(QVariant, QVariant(target))));
        CHECK(selection_state->property("activeModelId").toInt() == mid);
        CHECK(selection_state->property("activeComponentId").toInt() == cid);
        CHECK(model.findComponent(cid));
    }
    operation.reset();
    // 删除非当前项不改变选择。
    model.removeComponent(other_cid);
    CHECK(selection_state->property("activeModelId").toInt() == mid);
    CHECK(selection_state->property("activeComponentId").toInt() == cid);
    const Index other_mid = model.addModel("other", { });
    model.removeModel(other_mid);
    CHECK(selection_state->property("activeModelId").toInt() == mid);
    CHECK(selection_state->property("activeComponentId").toInt() == cid);
    // 直接修改模型层，验证界面响应实际删除通知，独立于对象树命令入口。
    model.removeComponent(cid);
    // 删除当前选中组件后重置选中，不自动选中剩余组件。
    CHECK(selection_state->property("activeModelId").toInt() == -1);
    CHECK(selection_state->property("activeComponentId").toInt() == -1);
    pumpEvents();
    CHECK(selection_state->property("activeModelId").toInt() == -1);
    CHECK(selection_state->property("activeComponentId").toInt() == -1);
    // 后续删除不改变已清空的选中。
    model.removeComponent(remaining_cid);
    CHECK(selection_state->property("activeModelId").toInt() == -1);
    CHECK(selection_state->property("activeComponentId").toInt() == -1);
    pumpEvents();
    CHECK(selection_state->property("activeModelId").toInt() == -1);
    CHECK(selection_state->property("activeComponentId").toInt() == -1);
    model.removeModel(mid);
    CHECK(selection_state->property("activeModelId").toInt() == -1);
    CHECK(selection_state->property("activeComponentId").toInt() == -1);
    pumpEvents();
    CHECK(selection_state->property("activeModelId").toInt() == -1);
    CHECK(selection_state->property("activeComponentId").toInt() == -1);
    // 整体删除带组件的当前模型同样清空选择。
    ComponentDatas model_components;
    model_components.push_back(std::make_unique<ComponentData>());
    model_components.push_back(std::make_unique<ComponentData>());
    const Index selected_mid = model.addModel("selected", std::move(model_components));
    selection_state->setProperty("activeModelId", selected_mid);
    selection_state->setProperty("activeComponentId", model.modelById(selected_mid)->componentIds()[0]);
    model.removeModel(selected_mid);
    CHECK(selection_state->property("activeModelId").toInt() == -1);
    CHECK(selection_state->property("activeComponentId").toInt() == -1);
    pumpEvents();
    CHECK(selection_state->property("activeModelId").toInt() == -1);
    CHECK(selection_state->property("activeComponentId").toInt() == -1);
}

TEST_CASE("Actual QML separates selection from make-current", "[QML][tree][selection]")
{
    application();
    QmlFixture f;
    auto& model = *f.manager->getModelManager();
    model.setUndoRecorder(nullptr);
    auto* tree_model = f.tree->findChild<TreeModel*>();
    auto* tree_view_object = f.tree->findChild<QObject*>("objectTreeView");
    auto* selection_state = f.selection_state;
    REQUIRE(tree_model);
    REQUIRE(tree_view_object);
    REQUIRE(selection_state);

    ComponentDatas components;
    auto first = std::make_unique<ComponentData>();
    first->mesh = std::make_unique<MeshData>();
    components.push_back(std::move(first));
    components.push_back(std::make_unique<ComponentData>());
    const Index model_id = model.addModel("selection fixture", std::move(components));
    const auto component_ids = model.modelById(model_id)->componentIds();
    REQUIRE(component_ids.size() == 2);
    REQUIRE(tree_model->refresh());

    auto* selection_model = tree_view_object->property("selectionModel").value<QItemSelectionModel*>();
    REQUIRE(selection_model);

    QQuickWindow host;
    host.resize(300, 600);
    auto* tree_page = qobject_cast<QQuickItem*>(f.tree.get());
    REQUIRE(tree_page);
    tree_page->setParentItem(host.contentItem());
    tree_page->setSize(QSizeF(300, 600));
    const auto cleanup = qScopeGuard([&] {
        host.hide();
        tree_page->setParentItem(nullptr);
    });
    host.show();
    QCoreApplication::processEvents();
    REQUIRE(QMetaObject::invokeMethod(tree_view_object, "expandRecursively",
        Q_ARG(int, -1), Q_ARG(int, -1)));
    REQUIRE(QMetaObject::invokeMethod(tree_view_object, "forceLayout"));
    QCoreApplication::processEvents();

    const QModelIndex first_index = tree_model->findIndexByNodeId(component_ids[0], 1);
    const QModelIndex second_index = tree_model->findIndexByNodeId(component_ids[1], 1);
    REQUIRE(first_index.isValid());
    REQUIRE(second_index.isValid());
    QQuickItem* first_delegate = nullptr;
    QQuickItem* second_delegate = nullptr;
    REQUIRE(QMetaObject::invokeMethod(tree_view_object, "itemAtIndex",
        Q_RETURN_ARG(QQuickItem*, first_delegate), Q_ARG(QModelIndex, first_index)));
    REQUIRE(QMetaObject::invokeMethod(tree_view_object, "itemAtIndex",
        Q_RETURN_ARG(QQuickItem*, second_delegate), Q_ARG(QModelIndex, second_index)));
    REQUIRE(first_delegate);
    REQUIRE(second_delegate);

    const auto selection_count = [&] {
        return selection_model->selectedIndexes().size();
    };

    // 普通点击只改选中，不切换活动对象。
    clickItem(host, *first_delegate);
    CHECK(selection_count() == 1);
    CHECK(selection_model->currentIndex() == first_index);
    CHECK(selection_state->property("activeModelId").toInt() == -1);
    CHECK(selection_state->property("activeComponentId").toInt() == -1);

    // 再次点击同一行保持选中。Ctrl 和 Shift 点击仍各自替换为单选。
    clickItem(host, *first_delegate);
    CHECK(selection_model->selectedIndexes() == QModelIndexList { first_index });
    CHECK(selection_state->property("activeComponentId").toInt() == -1);
    clickItem(host, *second_delegate, Qt::LeftButton, Qt::ControlModifier);
    CHECK(selection_model->selectedIndexes() == QModelIndexList { second_index });
    clickItem(host, *first_delegate, Qt::LeftButton, Qt::ShiftModifier);
    CHECK(selection_model->selectedIndexes() == QModelIndexList { first_index });
    clickAt(host, QPointF(host.width() / 2, host.height() - 8), Qt::LeftButton);
    CHECK_FALSE(selection_model->hasSelection());

    // 再次普通点击另一行替换选中，活动对象仍不变。
    clickItem(host, *second_delegate);
    CHECK(selection_count() == 1);
    CHECK_FALSE(selection_model->isSelected(first_index));
    CHECK(selection_model->isSelected(second_index));
    CHECK(selection_model->currentIndex() == second_index);
    CHECK(selection_state->property("activeComponentId").toInt() == -1);

    // 右键选中行打开菜单；单目标命令保持可用，设置活动组件只切换活动对象。
    clickItem(host, *second_delegate, Qt::RightButton);
    auto* make_current = f.tree->findChild<QObject*>("activeComponentItem");
    REQUIRE(make_current);
    CHECK(make_current->property("text").toString() == "设置活动组件");
    auto* menu = make_current->property("menu").value<QObject*>();
    REQUIRE(menu);
    CHECK(menu->property("visible").toBool());
    auto* delete_item = f.tree->findChild<QObject*>("objectTreeDeleteAction");
    REQUIRE(delete_item);
    CHECK(delete_item->property("enabled").toBool());
    REQUIRE(QMetaObject::invokeMethod(make_current, "triggered"));
    QCoreApplication::processEvents();
    CHECK(selection_state->property("activeModelId").toInt() == model_id);
    CHECK(selection_state->property("activeComponentId").toInt() == component_ids[1]);
    CHECK(selection_count() == 1);

    // 再选中其他行不会改变活动对象与加粗目标。
    clickItem(host, *first_delegate);
    CHECK(selection_count() == 1);
    CHECK(selection_state->property("activeComponentId").toInt() == component_ids[1]);
    QVariant emphasized;
    REQUIRE(QMetaObject::invokeMethod(f.tree.get(), "isNodeEmphasized",
        Q_RETURN_ARG(QVariant, emphasized),
        Q_ARG(QVariant, component_ids[1]), Q_ARG(QVariant, 1)));
    CHECK(emphasized.toBool());

    // undo/redo 应用后清空行选择；仍有效的活动对象保留。
    auto* undo = f.manager->getUndoStackAdaptor();
    REQUIRE(undo);
    REQUIRE(QMetaObject::invokeMethod(undo, "applied"));
    CHECK_FALSE(selection_model->hasSelection());
    CHECK(selection_state->property("activeComponentId").toInt() == component_ids[1]);

    // 重新左键选中当前活动 Component，右键菜单项切换为取消。
    clickItem(host, *second_delegate);
    clickItem(host, *second_delegate, Qt::RightButton);
    auto* cancel_current = f.tree->findChild<QObject*>("activeComponentItem");
    REQUIRE(cancel_current);
    CHECK(cancel_current->property("text").toString() == "取消活动组件");
    REQUIRE(QMetaObject::invokeMethod(cancel_current, "triggered"));
    QCoreApplication::processEvents();
    CHECK(selection_state->property("activeModelId").toInt() == -1);
    CHECK(selection_state->property("activeComponentId").toInt() == -1);
    CHECK(selection_count() == 1);

    // Mesh 行允许操作网格，但没有设置或取消活动组件的菜单项。
    const QModelIndex mesh_index = tree_model->index(0, 0, first_index);
    REQUIRE(mesh_index.isValid());
    QQuickItem* mesh_delegate = nullptr;
    REQUIRE(QMetaObject::invokeMethod(tree_view_object, "itemAtIndex",
        Q_RETURN_ARG(QQuickItem*, mesh_delegate), Q_ARG(QModelIndex, mesh_index)));
    REQUIRE(mesh_delegate);
    clickItem(host, *mesh_delegate);
    clickItem(host, *mesh_delegate, Qt::RightButton);
    auto* mesh_menu = f.tree->findChild<QObject*>("objectTreeNodeMenu");
    REQUIRE(mesh_menu);
    CHECK(mesh_menu->property("visible").toBool());
    CHECK_FALSE(make_current->property("visible").toBool());
    REQUIRE(QMetaObject::invokeMethod(mesh_menu, "close"));
}

TEST_CASE("Actual QML enforces set and cancel active component rules", "[QML][tree][selection]")
{
    application();
    QmlFixture f;
    auto& model = *f.manager->getModelManager();
    model.setUndoRecorder(nullptr);
    auto* tree_model = f.tree->findChild<TreeModel*>();
    auto* tree_view_object = f.tree->findChild<QObject*>("objectTreeView");
    auto* selection_state = f.selection_state;
    REQUIRE(tree_model);
    REQUIRE(tree_view_object);
    REQUIRE(selection_state);
    auto* selection_model = tree_view_object->property("selectionModel").value<QItemSelectionModel*>();
    REQUIRE(selection_model);

    ComponentDatas components;
    components.push_back(std::make_unique<ComponentData>());
    components.push_back(std::make_unique<ComponentData>());
    const Index model_id = model.addModel("active fixture", std::move(components));
    const auto component_ids = model.modelById(model_id)->componentIds();
    REQUIRE(component_ids.size() == 2);
    REQUIRE(tree_model->refresh());

    QQuickWindow host;
    host.resize(400, 600);
    auto* tree_page = qobject_cast<QQuickItem*>(f.tree.get());
    REQUIRE(tree_page);
    tree_page->setParentItem(host.contentItem());
    tree_page->setSize(QSizeF(300, 600));
    const auto cleanup = qScopeGuard([&] {
        host.hide();
        tree_page->setParentItem(nullptr);
    });
    host.show();
    QCoreApplication::processEvents();
    REQUIRE(QMetaObject::invokeMethod(tree_view_object, "expandRecursively",
        Q_ARG(int, -1), Q_ARG(int, -1)));
    REQUIRE(QMetaObject::invokeMethod(tree_view_object, "forceLayout"));
    QCoreApplication::processEvents();

    const QModelIndex first_index = tree_model->findIndexByNodeId(component_ids[0], 1);
    const QModelIndex second_index = tree_model->findIndexByNodeId(component_ids[1], 1);
    REQUIRE(first_index.isValid());
    REQUIRE(second_index.isValid());
    QQuickItem* first_delegate = nullptr;
    QQuickItem* second_delegate = nullptr;
    REQUIRE(QMetaObject::invokeMethod(tree_view_object, "itemAtIndex",
        Q_RETURN_ARG(QQuickItem*, first_delegate), Q_ARG(QModelIndex, first_index)));
    REQUIRE(QMetaObject::invokeMethod(tree_view_object, "itemAtIndex",
        Q_RETURN_ARG(QQuickItem*, second_delegate), Q_ARG(QModelIndex, second_index)));
    REQUIRE(first_delegate);
    REQUIRE(second_delegate);

    auto* active_item = f.tree->findChild<QObject*>("activeComponentItem");
    REQUIRE(active_item);
    const auto open_menu = [&](QQuickItem* delegate, const QModelIndex& index) -> QObject* {
        if (!selection_model->isSelected(index))
            selection_model->setCurrentIndex(index, QItemSelectionModel::ClearAndSelect);
        clickItem(host, *delegate, Qt::RightButton);
        auto* menu = active_item->property("menu").value<QObject*>();
        REQUIRE(menu);
        REQUIRE(menu->property("visible").toBool());
        return menu;
    };
    const auto close_menu = [](QObject* menu) {
        REQUIRE(QMetaObject::invokeMethod(menu, "close"));
        QCoreApplication::processEvents();
    };

    // 右键未选中行不改变选中，只打开全局菜单。
    clickItem(host, *first_delegate, Qt::RightButton);
    CHECK_FALSE(selection_model->hasSelection());
    auto* global_menu = f.tree->findChild<QObject*>("blankContextMenu");
    REQUIRE(global_menu);
    CHECK(global_menu->property("visible").toBool());
    close_menu(global_menu);

    // 未设置活动组件：菜单项为设置。
    auto* menu = open_menu(first_delegate, first_index);
    auto* item = active_item;
    CHECK(item->property("text").toString() == "设置活动组件");
    REQUIRE(QMetaObject::invokeMethod(item, "triggered"));
    QCoreApplication::processEvents();
    CHECK(selection_state->property("activeComponentId").toInt() == component_ids[0]);

    // 当前活动行：菜单项为取消。
    menu = open_menu(first_delegate, first_index);
    CHECK(item->property("text").toString() == "取消活动组件");
    close_menu(menu);

    // 其他行：菜单项为设置，触发后直接切换活动组件。
    menu = open_menu(second_delegate, second_index);
    CHECK(item->property("text").toString() == "设置活动组件");
    REQUIRE(QMetaObject::invokeMethod(item, "triggered"));
    QCoreApplication::processEvents();
    CHECK(selection_state->property("activeComponentId").toInt() == component_ids[1]);

    // 当前活动行取消后，恢复为设置文案。
    menu = open_menu(second_delegate, second_index);
    CHECK(item->property("text").toString() == "取消活动组件");
    REQUIRE(QMetaObject::invokeMethod(item, "triggered"));
    QCoreApplication::processEvents();
    CHECK(selection_state->property("activeModelId").toInt() == -1);
    CHECK(selection_state->property("activeComponentId").toInt() == -1);

    menu = open_menu(first_delegate, first_index);
    CHECK(item->property("text").toString() == "设置活动组件");
    close_menu(menu);
}

TEST_CASE("Actual QML clears selection on outside left press", "[QML][tree][selection]")
{
    application();
    QmlFixture f;
    auto& model = *f.manager->getModelManager();
    model.setUndoRecorder(nullptr);
    auto* tree_model = f.tree->findChild<TreeModel*>();
    auto* tree_view_object = f.tree->findChild<QObject*>("objectTreeView");
    auto* selection_state = f.selection_state;
    REQUIRE(tree_model);
    REQUIRE(tree_view_object);
    REQUIRE(selection_state);

    ComponentDatas components;
    components.push_back(std::make_unique<ComponentData>());
    const Index model_id = model.addModel("outside click fixture", std::move(components));
    const Index component_id = model.modelById(model_id)->componentIds().front();
    REQUIRE(tree_model->refresh());

    QQuickWindow host;
    host.resize(400, 600);
    auto* tree_page = qobject_cast<QQuickItem*>(f.tree.get());
    REQUIRE(tree_page);
    tree_page->setParentItem(host.contentItem());
    tree_page->setSize(QSizeF(300, 600));
    const auto cleanup = qScopeGuard([&] {
        host.hide();
        tree_page->setParentItem(nullptr);
    });
    host.show();
    QCoreApplication::processEvents();
    REQUIRE(QMetaObject::invokeMethod(tree_view_object, "expandRecursively",
        Q_ARG(int, -1), Q_ARG(int, -1)));
    REQUIRE(QMetaObject::invokeMethod(tree_view_object, "forceLayout"));
    QCoreApplication::processEvents();

    const QModelIndex component_index = tree_model->findIndexByNodeId(component_id, 1);
    REQUIRE(component_index.isValid());
    QQuickItem* delegate = nullptr;
    REQUIRE(QMetaObject::invokeMethod(tree_view_object, "itemAtIndex",
        Q_RETURN_ARG(QQuickItem*, delegate), Q_ARG(QModelIndex, component_index)));
    REQUIRE(delegate);
    auto* selection_model = tree_view_object->property("selectionModel").value<QItemSelectionModel*>();
    REQUIRE(selection_model);
    const QPointF inside_local = host.contentItem()->mapFromItem(delegate,
        delegate->width() / 2, delegate->height() / 2);
    const QPointF inside_global = host.mapToGlobal(inside_local.toPoint());
    const QPointF outside_global = host.mapToGlobal(QPoint(380, 500));
    const auto click = [&](Qt::MouseButton button) {
        QMouseEvent press(QEvent::MouseButtonPress, inside_local,
            host.mapToGlobal(inside_local.toPoint()), button, button, Qt::NoModifier);
        QCoreApplication::sendEvent(&host, &press);
        QMouseEvent release(QEvent::MouseButtonRelease, inside_local,
            host.mapToGlobal(inside_local.toPoint()), button, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(&host, &release);
        QCoreApplication::processEvents();
    };
    const auto press_outside = [&] {
        REQUIRE(QMetaObject::invokeMethod(f.tree.get(), "handleGlobalLeftPress",
            Q_ARG(QVariant, outside_global.x()), Q_ARG(QVariant, outside_global.y())));
    };
    const auto press_inside = [&] {
        REQUIRE(QMetaObject::invokeMethod(f.tree.get(), "handleGlobalLeftPress",
            Q_ARG(QVariant, inside_global.x()), Q_ARG(QVariant, inside_global.y())));
    };

    click(Qt::LeftButton);
    REQUIRE(selection_model->selectedIndexes().size() == 1);
    REQUIRE(QMetaObject::invokeMethod(f.tree.get(), "makeNodeCurrent",
        Q_ARG(QVariant, component_id), Q_ARG(QVariant, 1), Q_ARG(QVariant, component_id)));
    CHECK(selection_state->property("activeComponentId").toInt() == component_id);

    // 点击对象树外部：清空行选择，保留活动组件。
    press_outside();
    CHECK_FALSE(selection_model->hasSelection());
    CHECK(selection_state->property("activeModelId").toInt() == model_id);
    CHECK(selection_state->property("activeComponentId").toInt() == component_id);

    // 点击对象树内部：保持选择。
    click(Qt::LeftButton);
    REQUIRE(selection_model->selectedIndexes().size() == 1);
    press_inside();
    CHECK(selection_model->selectedIndexes().size() == 1);

    // 自身菜单打开时，外部按下先只关闭菜单，不清选择。
    click(Qt::RightButton);
    pumpEvents();
    REQUIRE(selection_model->selectedIndexes().size() == 1);
    press_outside();
    CHECK(selection_model->selectedIndexes().size() == 1);
    auto* menu = f.tree->findChild<QObject*>("objectTreeNodeMenu");
    REQUIRE(menu);
    REQUIRE(menu->property("visible").toBool());
    REQUIRE(QMetaObject::invokeMethod(menu, "close"));
    pumpEvents();
}

TEST_CASE("Actual QML shows unavailable menu for deep rows", "[QML][tree][selection]")
{
    application();
    QmlFixture f;
    auto& model = *f.manager->getModelManager();
    model.setUndoRecorder(nullptr);
    auto* tree_model = f.tree->findChild<TreeModel*>();
    auto* tree_view_object = f.tree->findChild<QObject*>("objectTreeView");
    auto* selection_state = f.selection_state;
    REQUIRE(tree_model);
    REQUIRE(tree_view_object);
    REQUIRE(selection_state);

    ComponentDatas components;
    auto component = std::make_unique<ComponentData>();
    component->mesh = std::make_unique<MeshData>();
    component->mesh->solid_types_.assign(1, 0);
    components.push_back(std::move(component));
    const Index model_id = model.addModel("deep menu fixture", std::move(components));
    const Index component_id = model.modelById(model_id)->componentIds().front();
    REQUIRE(tree_model->refresh());

    QQuickWindow host;
    host.resize(300, 600);
    auto* tree_page = qobject_cast<QQuickItem*>(f.tree.get());
    REQUIRE(tree_page);
    tree_page->setParentItem(host.contentItem());
    tree_page->setSize(QSizeF(300, 600));
    const auto cleanup = qScopeGuard([&] {
        host.hide();
        tree_page->setParentItem(nullptr);
    });
    host.show();
    QCoreApplication::processEvents();
    REQUIRE(QMetaObject::invokeMethod(tree_view_object, "expandRecursively",
        Q_ARG(int, -1), Q_ARG(int, -1)));
    REQUIRE(QMetaObject::invokeMethod(tree_view_object, "forceLayout"));
    QCoreApplication::processEvents();

    const QModelIndex component_index = tree_model->findIndexByNodeId(component_id, 1);
    REQUIRE(component_index.isValid());
    const QModelIndex mesh_index = tree_model->index(0, 0, component_index);
    REQUIRE(mesh_index.isValid());
    const QModelIndex sub_index = tree_model->index(0, 0, mesh_index);
    REQUIRE(sub_index.isValid());
    QQuickItem* delegate = nullptr;
    REQUIRE(QMetaObject::invokeMethod(tree_view_object, "itemAtIndex",
        Q_RETURN_ARG(QQuickItem*, delegate), Q_ARG(QModelIndex, sub_index)));
    REQUIRE(delegate);
    auto* selection_model = tree_view_object->property("selectionModel").value<QItemSelectionModel*>();
    REQUIRE(selection_model);

    // 左键选中深层行后，右键打开深层菜单。
    clickItem(host, *delegate);
    CHECK(selection_model->isSelected(sub_index));
    clickItem(host, *delegate, Qt::RightButton);
    CHECK(selection_state->property("activeModelId").toInt() == -1);

    auto* menu = f.tree->findChild<QObject*>("deepContextMenu");
    REQUIRE(menu);
    CHECK(menu->property("visible").toBool());
    auto* unavailable = findMenuItem(*f.tree, *menu, QStringLiteral("功能开发中"));
    REQUIRE(unavailable);
    CHECK_FALSE(unavailable->property("enabled").toBool());
    CHECK_FALSE(findMenuItem(*f.tree, *menu, QStringLiteral("设置活动组件")));
    CHECK_FALSE(findMenuItem(*f.tree, *menu, QStringLiteral("取消活动组件")));
    CHECK(selection_state->property("activeModelId").toInt() == -1);
    CHECK(selection_state->property("activeComponentId").toInt() == -1);
    CHECK(selection_model->isSelected(sub_index));
    REQUIRE(QMetaObject::invokeMethod(menu, "close"));
}

TEST_CASE("Actual QML navigates object tree rows with keyboard", "[QML][tree][selection]")
{
    application();
    QmlFixture f;
    auto& model = *f.manager->getModelManager();
    model.setUndoRecorder(nullptr);
    auto* tree_model = f.tree->findChild<TreeModel*>();
    auto* tree_view_object = f.tree->findChild<QObject*>("objectTreeView");
    REQUIRE(tree_model);
    REQUIRE(tree_view_object);
    auto* selection_model = tree_view_object->property("selectionModel").value<QItemSelectionModel*>();
    auto* tree_view = qobject_cast<QQuickItem*>(tree_view_object);
    REQUIRE(selection_model);
    REQUIRE(tree_view);

    ComponentDatas components;
    components.push_back(std::make_unique<ComponentData>());
    components.push_back(std::make_unique<ComponentData>());
    const Index model_id = model.addModel("keyboard fixture", std::move(components));
    const auto component_ids = model.modelById(model_id)->componentIds();
    REQUIRE(tree_model->refresh());

    QQuickWindow host;
    host.resize(300, 600);
    auto* tree_page = qobject_cast<QQuickItem*>(f.tree.get());
    REQUIRE(tree_page);
    tree_page->setParentItem(host.contentItem());
    tree_page->setSize(QSizeF(300, 600));
    const auto cleanup = qScopeGuard([&] {
        host.hide();
        tree_page->setParentItem(nullptr);
    });
    host.show();
    QCoreApplication::processEvents();
    REQUIRE(QMetaObject::invokeMethod(tree_view_object, "expandRecursively",
        Q_ARG(int, -1), Q_ARG(int, -1)));
    REQUIRE(QMetaObject::invokeMethod(tree_view_object, "forceLayout"));
    QCoreApplication::processEvents();

    const QModelIndex first_index = tree_model->findIndexByNodeId(component_ids[0], 1);
    const QModelIndex second_index = tree_model->findIndexByNodeId(component_ids[1], 1);
    REQUIRE(first_index.isValid());
    REQUIRE(second_index.isValid());
    tree_view->forceActiveFocus();
    const auto select_first = [&] {
        REQUIRE(QMetaObject::invokeMethod(f.tree.get(), "selectRow",
            Q_ARG(QVariant, QVariant::fromValue(first_index))));
    };
    const auto send_key = [&](int key, Qt::KeyboardModifiers modifiers) {
        QKeyEvent press(QEvent::KeyPress, key, modifiers);
        QCoreApplication::sendEvent(&host, &press);
        QKeyEvent release(QEvent::KeyRelease, key, modifiers);
        QCoreApplication::sendEvent(&host, &release);
        QCoreApplication::processEvents();
    };

    // 普通方向键：移动并替换选中。
    select_first();
    send_key(Qt::Key_Down, Qt::NoModifier);
    CHECK(selection_model->selectedIndexes().size() == 1);
    CHECK(selection_model->isSelected(second_index));
    CHECK(selection_model->currentIndex() == second_index);

    // 带修饰键的方向键仍按单选处理，不产生多选。
    select_first();
    send_key(Qt::Key_Down, Qt::ControlModifier);
    CHECK(selection_model->selectedIndexes().size() == 1);
    CHECK(selection_model->isSelected(second_index));
    CHECK(selection_model->currentIndex() == second_index);

    select_first();
    send_key(Qt::Key_Down, Qt::ShiftModifier);
    CHECK(selection_model->selectedIndexes().size() == 1);
    CHECK(selection_model->isSelected(second_index));
    CHECK(selection_model->currentIndex() == second_index);
}

TEST_CASE("Actual QML emphasizes only model and component rows", "[QML][tree][selection]")
{
    application();
    QmlFixture f;
    auto& model = *f.manager->getModelManager();
    model.setUndoRecorder(nullptr);
    auto* tree_model = f.tree->findChild<TreeModel*>();
    REQUIRE(tree_model);

    ComponentDatas components;
    auto component = std::make_unique<ComponentData>();
    component->mesh = std::make_unique<MeshData>();
    components.push_back(std::move(component));
    const Index model_id = model.addModel("emphasis fixture", std::move(components));
    const Index component_id = model.modelById(model_id)->componentIds().front();
    REQUIRE(tree_model->refresh());

    const QModelIndex component_index = tree_model->findIndexByNodeId(component_id, 1);
    REQUIRE(component_index.isValid());
    const QModelIndex mesh_index = tree_model->index(0, 0, component_index);
    REQUIRE(mesh_index.isValid());
    const Index mesh_node_id = tree_model->data(mesh_index, TreeModel::NodeIdRole).toInt();

    const auto make_current = [&](Index node_id, int depth, Index owner_id) {
        REQUIRE(QMetaObject::invokeMethod(f.tree.get(), "makeNodeCurrent",
            Q_ARG(QVariant, node_id), Q_ARG(QVariant, depth), Q_ARG(QVariant, owner_id)));
    };
    const auto emphasized = [&](Index node_id, int depth) {
        QVariant result;
        REQUIRE(QMetaObject::invokeMethod(f.tree.get(), "isNodeEmphasized",
            Q_RETURN_ARG(QVariant, result), Q_ARG(QVariant, node_id), Q_ARG(QVariant, depth)));
        return result.toBool();
    };

    // depth>1 不能设置活动组件，调用不改变活动目标。
    make_current(mesh_node_id, 2, component_id);
    CHECK_FALSE(emphasized(model_id, 0));
    CHECK_FALSE(emphasized(component_id, 1));
    CHECK_FALSE(emphasized(mesh_node_id, 2));

    // 设置活动组件到 Model：Model 与其首个 Component 加粗。
    make_current(model_id, 0, -1);
    CHECK(emphasized(model_id, 0));
    CHECK(emphasized(component_id, 1));
    CHECK_FALSE(emphasized(mesh_node_id, 2));

    model.removeModel(model_id);
    pumpEvents();
}

TEST_CASE("Actual QML deletes the selected object tree node", "[QML][tree][selection][delete]")
{
    application();
    QmlFixture f;
    auto& model = *f.manager->getModelManager();
    model.setUndoRecorder(nullptr);
    auto* tree_model = f.tree->findChild<TreeModel*>();
    auto* selection_state = f.selection_state;
    REQUIRE(tree_model);
    REQUIRE(selection_state);

    ComponentDatas components;
    auto first = std::make_unique<ComponentData>();
    first->mesh = std::make_unique<MeshData>();
    components.push_back(std::move(first));
    components.push_back(std::make_unique<ComponentData>());
    const Index model_id = model.addModel("delete fixture", std::move(components));
    const auto component_ids = model.modelById(model_id)->componentIds();
    const Index component_id = component_ids[0];
    REQUIRE(tree_model->refresh());

    const auto select_index = [&](const QModelIndex& index) {
        REQUIRE(QMetaObject::invokeMethod(f.tree.get(), "selectRow",
            Q_ARG(QVariant, QVariant::fromValue(index))));
    };
    const auto delete_selected = [&] {
        QVariant deleted;
        REQUIRE(QMetaObject::invokeMethod(f.tree.get(), "deleteSelectedNode",
            Q_RETURN_ARG(QVariant, deleted)));
        return deleted.toBool();
    };

    // 无选中时不执行删除。
    CHECK_FALSE(delete_selected());
    const QModelIndex first_component_index = tree_model->findIndexByNodeId(component_ids[0], 1);
    REQUIRE(first_component_index.isValid());
    CHECK(model.findComponent(component_ids[0]));
    CHECK(model.findComponent(component_ids[1]));

    // make current 后删除 Mesh：组件保留，活动对象保留。
    REQUIRE(QMetaObject::invokeMethod(f.tree.get(), "makeNodeCurrent",
        Q_ARG(QVariant, component_id), Q_ARG(QVariant, 1), Q_ARG(QVariant, component_id)));
    const QModelIndex mesh_index = tree_model->index(0, 0, first_component_index);
    REQUIRE(mesh_index.isValid());
    const Index mesh_node_id = tree_model->data(mesh_index, TreeModel::NodeIdRole).toInt();
    select_index(mesh_index);
    CHECK(delete_selected());
    CHECK(model.findComponent(component_id));
    CHECK(model.findComponent(component_id)->mesh == nullptr);
    CHECK(selection_state->property("activeModelId").toInt() == model_id);
    CHECK(selection_state->property("activeComponentId").toInt() == component_id);
    // 等待树结构移除 Mesh 行后，行选择随之失效，重复 Delete 不会删除父组件。
    REQUIRE(waitForCondition([&] {
        return !tree_model->findIndexByNodeId(mesh_node_id, 2).isValid();
    }));
    CHECK_FALSE(delete_selected());
    CHECK(model.findComponent(component_id));

    // 删除活动 Component：所属模型保留，活动对象清理。
    select_index(tree_model->findIndexByNodeId(component_id, 1));
    CHECK(delete_selected());
    CHECK(model.findComponent(component_id) == nullptr);
    CHECK(selection_state->property("activeModelId").toInt() == -1);
    CHECK(selection_state->property("activeComponentId").toInt() == -1);

    // 删除 Model：模型移除。
    select_index(tree_model->findIndexByNodeId(model_id, 0));
    CHECK(delete_selected());
    CHECK(model.modelById(model_id) == nullptr);
    CHECK(selection_state->property("activeModelId").toInt() == -1);
    CHECK(selection_state->property("activeComponentId").toInt() == -1);

    pumpEvents();
}

TEST_CASE("Actual QML preserves expanded rows across incremental imports and deletes", "[QML][tree]")
{
    application();
    QmlFixture f;
    auto& model = *f.manager->getModelManager();
    model.setUndoRecorder(nullptr);
    auto* tree_model = f.tree->findChild<TreeModel*>();
    auto* tree_view = f.tree->findChild<QObject*>("objectTreeView");
    REQUIRE(tree_model);
    REQUIRE(tree_view);

    auto make_components = [] {
        ComponentDatas components;
        auto component = std::make_unique<ComponentData>();
        component->mesh = std::make_unique<MeshData>();
        components.push_back(std::move(component));
        return components;
    };

    const Index first_model = model.addModel("first", make_components());
    const Index second_model = model.addModel("second", make_components());
    REQUIRE(tree_model->refresh());
    REQUIRE(QMetaObject::invokeMethod(tree_view, "expandRecursively",
        Q_ARG(int, -1), Q_ARG(int, -1)));
    REQUIRE(QMetaObject::invokeMethod(tree_view, "forceLayout"));
    QCoreApplication::processEvents();

    const Index target_component = model.modelById(second_model)->componentIds().front();
    auto row_of = [&](const QModelIndex& index) {
        int row = -1;
        REQUIRE(QMetaObject::invokeMethod(tree_view, "rowAtIndex",
            Q_RETURN_ARG(int, row), Q_ARG(QModelIndex, index)));
        return row;
    };
    auto is_expanded = [&](int row) {
        bool expanded = false;
        REQUIRE(QMetaObject::invokeMethod(tree_view, "isExpanded",
            Q_RETURN_ARG(bool, expanded), Q_ARG(int, row)));
        return expanded;
    };

    int resets = 0;
    QObject::connect(tree_model, &QAbstractItemModel::modelReset, [&] { ++resets; });

    const int initial_row = row_of(tree_model->findIndexByNodeId(target_component, 1));
    REQUIRE(initial_row >= 0);
    REQUIRE(is_expanded(initial_row));

    const Index third_model = model.addModel("third", make_components());
    QCoreApplication::processEvents();
    CHECK(resets == 0);
    int row = row_of(tree_model->findIndexByNodeId(target_component, 1));
    REQUIRE(row >= 0);
    CHECK(is_expanded(row));

    model.removeModel(first_model);
    QCoreApplication::processEvents();
    CHECK(resets == 0);
    row = row_of(tree_model->findIndexByNodeId(target_component, 1));
    REQUIRE(row >= 0);
    CHECK(is_expanded(row));

    model.removeModel(third_model);
    QCoreApplication::processEvents();
    CHECK(resets == 0);
    row = row_of(tree_model->findIndexByNodeId(target_component, 1));
    REQUIRE(row >= 0);
    CHECK(is_expanded(row));
}

TEST_CASE("Actual QML expands and collapses object tree subtrees", "[QML][tree]")
{
    application();
    QmlFixture f;
    auto& model = *f.manager->getModelManager();
    model.setUndoRecorder(nullptr);
    auto* tree_model = f.tree->findChild<TreeModel*>();
    auto* tree_view = f.tree->findChild<QObject*>("objectTreeView");
    REQUIRE(tree_model);
    REQUIRE(tree_view);

    auto make_component = [](bool with_solid, bool with_geometry) {
        auto component = std::make_unique<ComponentData>();
        component->mesh = std::make_unique<MeshData>();
        component->mesh->vertex_positions_ = { { 0.0, 0.0, 0.0 }, { 1.0, 0.0, 0.0 }, { 0.0, 1.0, 0.0 } };
        component->mesh->vertex_count_ = 3;
        component->mesh->face_vertices_offset_.assign(2, 0);
        if (with_solid)
            component->mesh->solid_types_.assign(1, 0);
        if (with_geometry)
            component->geometry = std::make_unique<GeometryData>();
        return component;
    };

    ComponentDatas components_a;
    components_a.push_back(make_component(true, true));
    const Index model_a = model.addModel("levels-a", std::move(components_a));
    ComponentDatas components_b;
    components_b.push_back(make_component(false, false));
    const Index model_b = model.addModel("levels-b", std::move(components_b));
    REQUIRE(tree_model->refresh());

    const Index component_a = model.modelById(model_a)->componentIds().front();
    const Index component_b = model.modelById(model_b)->componentIds().front();
    const QModelIndex model_a_index = tree_model->findIndexByNodeId(model_a, 0);
    const QModelIndex model_b_index = tree_model->findIndexByNodeId(model_b, 0);
    const QModelIndex component_a_index = tree_model->findIndexByNodeId(component_a, 1);
    const QModelIndex component_b_index = tree_model->findIndexByNodeId(component_b, 1);
    REQUIRE(model_a_index.isValid());
    REQUIRE(model_b_index.isValid());
    REQUIRE(component_a_index.isValid());
    REQUIRE(component_b_index.isValid());
    const QModelIndex mesh_a_index = tree_model->index(0, 0, component_a_index);
    const QModelIndex mesh_b_index = tree_model->index(0, 0, component_b_index);
    REQUIRE(mesh_a_index.isValid());
    REQUIRE(mesh_b_index.isValid());
    const QModelIndex mesh_child_index = tree_model->index(0, 0, mesh_a_index);
    REQUIRE(mesh_child_index.isValid());

    auto settle = [&] {
        REQUIRE(QMetaObject::invokeMethod(tree_view, "forceLayout"));
        QCoreApplication::processEvents();
    };
    auto row_of = [&](const QModelIndex& index) {
        int row = -1;
        REQUIRE(QMetaObject::invokeMethod(tree_view, "rowAtIndex",
            Q_RETURN_ARG(int, row), Q_ARG(QModelIndex, index)));
        return row;
    };
    auto is_expanded = [&](int row) {
        bool expanded = false;
        REQUIRE(QMetaObject::invokeMethod(tree_view, "isExpanded",
            Q_RETURN_ARG(bool, expanded), Q_ARG(int, row)));
        return expanded;
    };
    auto rows = [&] { return tree_view->property("rows").toInt(); };
    auto expand_subtree = [&](const QModelIndex& index) {
        const int row = row_of(index);
        REQUIRE(row >= 0);
        REQUIRE(QMetaObject::invokeMethod(f.tree.get(), "expandSubtree", Q_ARG(QVariant, row)));
        settle();
    };
    auto collapse_subtree = [&](const QModelIndex& index) {
        const int row = row_of(index);
        REQUIRE(row >= 0);
        REQUIRE(QMetaObject::invokeMethod(f.tree.get(), "collapseSubtree", Q_ARG(QVariant, row)));
        settle();
    };
    auto expand_all = [&] {
        REQUIRE(QMetaObject::invokeMethod(f.tree.get(), "expandSubtree", Q_ARG(QVariant, -1)));
        settle();
    };
    auto collapse_all = [&] {
        REQUIRE(QMetaObject::invokeMethod(f.tree.get(), "collapseSubtree", Q_ARG(QVariant, -1)));
        settle();
    };

    REQUIRE(QMetaObject::invokeMethod(tree_view, "collapseRecursively", Q_ARG(int, -1)));
    settle();
    CHECK(rows() == 2);

    // 全部展开模型子树：递归到所有叶子，但不影响其他模型。
    expand_subtree(model_a_index);
    REQUIRE(row_of(model_a_index) >= 0);
    CHECK(is_expanded(row_of(model_a_index)));
    REQUIRE(row_of(component_a_index) >= 0);
    CHECK(is_expanded(row_of(component_a_index)));
    REQUIRE(row_of(mesh_a_index) >= 0);
    CHECK(is_expanded(row_of(mesh_a_index)));
    REQUIRE(row_of(mesh_child_index) >= 0);
    CHECK_FALSE(is_expanded(row_of(mesh_child_index)));
    REQUIRE(row_of(model_b_index) >= 0);
    CHECK_FALSE(is_expanded(row_of(model_b_index)));
    CHECK(rows() == 7);

    // 折叠组件子树只收起该组件及其后代。
    collapse_subtree(component_a_index);
    REQUIRE(row_of(component_a_index) >= 0);
    CHECK_FALSE(is_expanded(row_of(component_a_index)));
    CHECK(row_of(mesh_a_index) == -1);
    CHECK(rows() == 3);

    expand_subtree(component_a_index);
    REQUIRE(row_of(mesh_a_index) >= 0);
    CHECK(is_expanded(row_of(mesh_a_index)));
    CHECK(rows() == 7);

    collapse_subtree(mesh_a_index);
    REQUIRE(row_of(mesh_a_index) >= 0);
    CHECK_FALSE(is_expanded(row_of(mesh_a_index)));
    CHECK(row_of(mesh_child_index) == -1);
    CHECK(rows() == 5);

    expand_subtree(mesh_a_index);
    REQUIRE(row_of(mesh_child_index) >= 0);
    CHECK(rows() == 7);

    collapse_subtree(model_a_index);
    CHECK(row_of(component_a_index) == -1);
    CHECK(rows() == 2);

    expand_subtree(model_b_index);
    REQUIRE(row_of(model_b_index) >= 0);
    CHECK(is_expanded(row_of(model_b_index)));
    REQUIRE(row_of(component_b_index) >= 0);
    CHECK(is_expanded(row_of(component_b_index)));
    REQUIRE(row_of(mesh_b_index) >= 0);
    CHECK(is_expanded(row_of(mesh_b_index)));
    CHECK(rows() == 5);

    collapse_subtree(model_b_index);
    CHECK(rows() == 2);

    // 空白区全局展开/折叠作用于所有模型。
    expand_all();
    CHECK(rows() == 10);
    CHECK(is_expanded(row_of(model_a_index)));
    CHECK(is_expanded(row_of(model_b_index)));

    collapse_all();
    CHECK(rows() == 2);

    model.removeModel(model_a);
    model.removeModel(model_b);
    REQUIRE(waitForCondition([&] { return tree_model->rowCount() == 0; }));
    settle();
    CHECK(rows() == 0);
}

TEST_CASE("Actual undo clears offscreen selectors only after successful restoration", "[QML][undo]")
{
    application();
    QmlFixture f;
    auto* manager = f.manager;
    auto* app = f.app;
    auto* selection_state = f.selection_state;
    auto& model = *manager->getModelManager();
    auto& system = *manager->getFeatureSystemAdaptor()->featureSystem();
    systems::feature::HandlerMetaData meta;
    meta.name = "ManySelectors";
    REQUIRE(system.registerHandler(meta, systems::feature::FeatureSystem::SystemHandlerPtr { std::make_unique<ManySelectors>().release() }));
    auto* info = manager->getFeatureSystemAdaptor()->getFeaturesInfo().front();
    QJSValue active = f.engine.newObject();
    // 普通功能也使用统一入口身份；视口外参数仍由同一会话模型清理。
    active.setProperty("entryId", QStringLiteral("feature:ManySelectors:功能"));
    active.setProperty("isFeature", true);
    active.setProperty("info", f.engine.newQObject(info));
    app->setProperty("activeOperation", QVariant::fromValue(active));
    QSelection selection(std::make_unique<Selection>());
    selection.get()->ids = { 123 };
    selection.get()->type = ElementEnum::Face;
    for (int i = 0; i < 50; ++i)
        REQUIRE(manager->getFeatureSystemAdaptor()->setParameter("ManySelectors", i, QVariant::fromValue(&selection)));
    selection_state->setProperty("listeningSelectorIndex", 49);
    const auto revision = selection_state->property("selectionRevision").toInt();
    auto* undo = manager->getUndoStackAdaptor();
    int applied = 0;
    QObject::connect(undo, &QUndoStackAdaptor::applied, [&] { ++applied; });
    // 空历史和忙时拒绝都不得触发选择清理。
    undo->undo();
    CHECK(applied == 0);
    const Index mid = std::any_cast<Index>(system.invoke("ManySelectors"));
    REQUIRE(model.modelById(mid));
    REQUIRE(undo->canUndo());
    auto operation = model.beginWriteOperation(false);
    undo->undo();
    CHECK(applied == 0);
    CHECK(model.modelById(mid));
    CHECK(selection_state->property("listeningSelectorIndex").toInt() == 49);
    CHECK(selection_state->property("selectionRevision").toInt() == revision);
    for (int i = 0; i < 50; ++i)
        CHECK(*system.params("ManySelectors")->value(i).get<ArgTypeEnum::Selector>());
    operation.reset();
    undo->undo();
    CHECK(applied == 1);
    CHECK_FALSE(model.modelById(mid));
    CHECK(selection_state->property("listeningSelectorIndex").toInt() == -1);
    CHECK(selection_state->property("selectionRevision").toInt() > revision);
    for (int i = 0; i < 50; ++i)
        CHECK_FALSE(*system.params("ManySelectors")->value(i).get<ArgTypeEnum::Selector>());
    // redo 同样经真实恢复路径触发清理。
    REQUIRE(undo->canRedo());
    REQUIRE(manager->getFeatureSystemAdaptor()->setParameter("ManySelectors", 49, QVariant::fromValue(&selection)));
    selection_state->setProperty("listeningSelectorIndex", 49);
    undo->redo();
    CHECK(applied == 2);
    CHECK(model.modelById(mid));
    CHECK(selection_state->property("listeningSelectorIndex").toInt() == -1);
    CHECK_FALSE(*system.params("ManySelectors")->value(49).get<ArgTypeEnum::Selector>());
}

namespace {
class AddViewportFixtureModel : public systems::feature::FeatureHandler {
public:
    std::string name;
    ComponentDatas components;

    std::any execute(systems::feature::FeatureContext& ctx) override
    {
        return ctx.model.addModel(name, std::move(components));
    }
};

//! @brief 用真实对象树和选择载荷验证视口的 GUI 发布入口。
struct ViewportTreeFixture {
    QmlFixture qml { QmlFixture::Components::ObjectTreeOnly };
    QQuickWindow host;
    QSelection payload;
    std::unique_ptr<QObject> source;
    QObject* registry = nullptr;
    TreeModel* tree = nullptr;
    QQuickItem* view = nullptr;
    QQuickItem* page = nullptr;
    QItemSelectionModel* selection = nullptr;
    AddViewportFixtureModel* add_model = nullptr;

    explicit ViewportTreeFixture(int height = 240)
    {
        auto handler = std::make_unique<AddViewportFixtureModel>();
        add_model = handler.get();
        auto& features = *qml.manager->getFeatureSystemAdaptor()->featureSystem();
        REQUIRE(features.registerHandler({ "AddViewportFixtureModel" },
            systems::feature::FeatureSystem::SystemHandlerPtr { handler.release() }));
        tree = qml.tree->findChild<TreeModel*>();
        view = qml.tree->findChild<QQuickItem*>("objectTreeView");
        page = qobject_cast<QQuickItem*>(qml.tree.get());
        REQUIRE(tree);
        REQUIRE(view);
        REQUIRE(page);
        selection = view->property("selectionModel").value<QItemSelectionModel*>();
        REQUIRE(selection);
        registry = qml.app->property("registry").value<QObject*>();
        REQUIRE(registry);
        REQUIRE(qml.selection_state->setProperty("selectMode", QStringLiteral("Component")));

        QQmlComponent component(&qml.engine);
        component.setData(R"QML(import QtQml
QtObject {
    property var selectedIDs: null
    signal selectedChanged()
})QML",
            QUrl("qrc:/undo-ui/ViewportSelectionSource.qml"));
        REQUIRE(waitForCondition([&] { return !component.isLoading(); }));
        INFO(component.errorString().toStdString());
        REQUIRE(component.isReady());
        source.reset(component.create());
        REQUIRE(source);
        REQUIRE(registry->setProperty("renderWindow", QVariant::fromValue(source.get())));
        REQUIRE(qml.selection_state->property("listeningSelectorIndex").toInt() == -1);

        host.resize(300, height);
        page->setParentItem(host.contentItem());
        page->setSize(QSizeF(300, height));
        host.show();
        settle();
    }
    ~ViewportTreeFixture()
    {
        registry->setProperty("renderWindow", QVariant::fromValue<QObject*>(nullptr));
        host.hide();
        page->setParentItem(nullptr);
    }
    Index addModel(const std::string& name, int component_count)
    {
        add_model->name = name;
        for (int i = 0; i < component_count; ++i) {
            auto component = std::make_unique<ComponentData>();
            component->name = name + " component " + std::to_string(i + 1);
            component->mesh = std::make_unique<MeshData>();
            add_model->components.push_back(std::move(component));
        }
        auto& features = *qml.manager->getFeatureSystemAdaptor()->featureSystem();
        return std::any_cast<Index>(features.invoke("AddViewportFixtureModel"));
    }
    QModelIndex componentIndex(Index id) const
    {
        return tree->findIndexByNodeId(id, 1);
    }
    void publish(ElementEnum::Type type, const QList<Index>& ids)
    {
        auto data = std::make_shared<Selection>();
        data->type = type;
        data->ids.assign(ids.begin(), ids.end());
        payload.set(std::move(data));
        REQUIRE(source->setProperty("selectedIDs", QVariant::fromValue(&payload)));
        REQUIRE(QMetaObject::invokeMethod(source.get(), "selectedChanged"));
    }
    void settle()
    {
        REQUIRE(QMetaObject::invokeMethod(view, "forceLayout"));
        pumpEvents();
    }
    void expandAll()
    {
        REQUIRE(QMetaObject::invokeMethod(view, "expandRecursively", Q_ARG(int, -1), Q_ARG(int, -1)));
        settle();
    }
    int rowOf(const QModelIndex& index) const
    {
        int row = -1;
        REQUIRE(QMetaObject::invokeMethod(view, "rowAtIndex", Q_RETURN_ARG(int, row), Q_ARG(QModelIndex, index)));
        return row;
    }
    bool isRowVisible(const QModelIndex& index) const
    {
        const int row = rowOf(index);
        return row >= 0 && row >= view->property("topRow").toInt() && row <= view->property("bottomRow").toInt();
    }
    QQuickItem* delegateAt(const QModelIndex& index) const
    {
        QQuickItem* delegate = nullptr;
        REQUIRE(QMetaObject::invokeMethod(view, "itemAtIndex", Q_RETURN_ARG(QQuickItem*, delegate),
            Q_ARG(QModelIndex, index)));
        REQUIRE(delegate);
        return delegate;
    }
    void clickRow(const QModelIndex& index, Qt::MouseButton button = Qt::LeftButton)
    {
        clickItem(host, *delegateAt(index), button);
    }
    void clickBlank(Qt::MouseButton button)
    {
        clickAt(host, QPointF(host.width() / 2, host.height() - 8), button);
    }
    void pressOutside()
    {
        const auto outside = host.mapToGlobal(QPoint(host.width() + 10, host.height() / 2));
        REQUIRE(QMetaObject::invokeMethod(qml.tree.get(), "handleGlobalLeftPress",
            Q_ARG(QVariant, outside.x()), Q_ARG(QVariant, outside.y())));
    }
    void pressDelete()
    {
        QKeyEvent press(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
        QCoreApplication::sendEvent(&host, &press);
        QKeyEvent release(QEvent::KeyRelease, Qt::Key_Delete, Qt::NoModifier);
        QCoreApplication::sendEvent(&host, &release);
    }
};
}

TEST_CASE("Actual QML mirrors a viewport pick to the exact selected tree row", "[QML][tree][viewport-selection]")
{
    application();
    ViewportTreeFixture f;
    auto& model = *f.qml.manager->getModelManager();
    const Index first_model = f.addModel("first model", 2);
    const Index second_model = f.addModel("second model", 1);
    REQUIRE(f.tree->refresh());
    const auto components = model.modelById(first_model)->componentIds();
    const Index picked_id = components[1];
    // 模型和组件有独立 ID 域，数值相同时也必须选中正确层级。
    REQUIRE(picked_id == second_model);
    const auto picked = f.componentIndex(picked_id);
    const auto same_number_model = f.tree->findIndexByNodeId(second_model, 0);
    REQUIRE(picked.isValid());
    REQUIRE(same_number_model.isValid());
    REQUIRE(f.qml.selection_state->setProperty("activeModelId", first_model));
    REQUIRE(f.qml.selection_state->setProperty("activeComponentId", components[0]));
    f.expandAll();
    f.selection->setCurrentIndex(same_number_model, QItemSelectionModel::NoUpdate);

    QQuickItem keyboard_target(f.host.contentItem());
    keyboard_target.forceActiveFocus();
    REQUIRE(f.host.activeFocusItem() == &keyboard_target);
    f.publish(ElementEnum::Component, { picked_id });
    REQUIRE(f.selection->selectedIndexes() == QModelIndexList { picked });
    CHECK(f.delegateAt(picked)->property("selected").toBool());
    CHECK_FALSE(f.delegateAt(same_number_model)->property("selected").toBool());
    CHECK(f.selection->currentIndex() == same_number_model);
    CHECK(f.host.activeFocusItem() == &keyboard_target);
    CHECK(f.qml.selection_state->property("activeModelId").toInt() == first_model);
    CHECK(f.qml.selection_state->property("activeComponentId").toInt() == components[0]);

    // 视口从空选区拾取时，即使树里已经手动选了同一行也要定位。
    f.publish(ElementEnum::Component, {});
    f.clickRow(picked);
    REQUIRE(QMetaObject::invokeMethod(f.view, "collapseRecursively", Q_ARG(int, f.rowOf(picked.parent()))));
    f.settle();
    REQUIRE(f.rowOf(picked) == -1);
    f.publish(ElementEnum::Component, { picked_id });
    REQUIRE(waitForCondition([&] { return f.isRowVisible(picked); }));
    CHECK(f.selection->selectedIndexes() == QModelIndexList { picked });
    CHECK(f.selection->currentIndex() == picked);
}

TEST_CASE("Actual QML selects a viewport pick before the scheduled tree refresh", "[QML][tree][viewport-selection]")
{
    application();
    ViewportTreeFixture f;
    const auto model_id = f.addModel("pending tree refresh", 1);
    auto& model = *f.qml.manager->getModelManager();
    const auto id = model.modelById(model_id)->componentIds().front();
    REQUIRE_FALSE(f.componentIndex(id).isValid());

    f.publish(ElementEnum::Component, { id });
    const auto index = f.componentIndex(id);
    REQUIRE(index.isValid());
    CHECK(f.selection->selectedIndexes() == QModelIndexList { index });
    f.settle();
    CHECK(f.rowOf(index) >= 0);
    CHECK(f.isRowVisible(index));
}

TEST_CASE("Actual QML clears object tree selection by its source", "[QML][tree][viewport-selection]")
{
    application();
    ViewportTreeFixture f;
    auto& model = *f.qml.manager->getModelManager();
    const auto model_id = f.addModel("selection source", 2);
    const auto ids = model.modelById(model_id)->componentIds();
    REQUIRE(f.tree->refresh());
    f.expandAll();
    const auto first = f.componentIndex(ids[0]);
    f.publish(ElementEnum::Component, { ids[0], ids[1] });
    REQUIRE(f.selection->selectedIndexes().size() == 2);
    f.pressOutside();
    REQUIRE(f.selection->selectedIndexes().size() == 2);

    SECTION("clear the viewport selection") { f.publish(ElementEnum::Component, {}); }
    SECTION("receive a non-component selection") { f.publish(ElementEnum::Face, { ids[0] }); }
    SECTION("switch selection mode and ignore a late component snapshot")
    {
        REQUIRE(f.qml.selection_state->setProperty("selectMode", QStringLiteral("Face")));
        CHECK_FALSE(f.selection->hasSelection());
        f.publish(ElementEnum::Component, { ids[0] });
    }
    SECTION("click blank space in the tree") { f.clickBlank(Qt::LeftButton); }
    SECTION("let a manual row take over from the viewport")
    {
        f.clickRow(first);
        REQUIRE(f.selection->selectedIndexes() == QModelIndexList { first });
        REQUIRE(f.selection->currentIndex() == first);
        CHECK(f.payload.getAsComponentIds().size() == 2);
        f.publish(ElementEnum::Component, {});
        REQUIRE(f.selection->selectedIndexes() == QModelIndexList { first });
        REQUIRE(f.qml.selection_state->setProperty("selectMode", QStringLiteral("Edge")));
        REQUIRE(f.selection->selectedIndexes() == QModelIndexList { first });
        f.pressOutside();
    }
    CHECK_FALSE(f.selection->hasSelection());
}

TEST_CASE("Quality result row survives viewport selection cleanup", "[QML][tree][viewport-selection][quality-display]")
{
    application();
    ViewportTreeFixture f;
    const auto model_id = f.addModel("quality result", 20);
    const auto ids = f.qml.manager->getModelManager()->modelById(model_id)->componentIds();
    REQUIRE(f.tree->refresh());
    const auto picked = f.componentIndex(ids.front());
    const auto result = f.componentIndex(ids.back());

    // 先从视口拾取第一项，再用质量结果的定位入口选中屏外的末项。
    f.publish(ElementEnum::Component, { ids.front() });
    REQUIRE(f.selection->selectedIndexes() == QModelIndexList { picked });
    REQUIRE(waitForCondition([&] { return f.isRowVisible(picked); }));
    REQUIRE_FALSE(f.isRowVisible(result));
    REQUIRE(QMetaObject::invokeMethod(f.page, "selectComponent", Q_ARG(QVariant, ids.back())));
    REQUIRE(f.selection->selectedIndexes() == QModelIndexList { result });
    REQUIRE(waitForCondition([&] { return f.isRowVisible(result); }));

    SECTION("clear the viewport pick") { f.publish(ElementEnum::Component, {}); }
    SECTION("leave component picking") { REQUIRE(f.qml.selection_state->setProperty("selectMode", QStringLiteral("Face"))); }
    CHECK(f.selection->selectedIndexes() == QModelIndexList { result });
    CHECK(f.qml.selection_state->property("activeComponentId").toInt() == ids.back());
}

TEST_CASE("Actual QML locates only additions between viewport component snapshots", "[QML][tree][viewport-selection]")
{
    application();
    ViewportTreeFixture f;
    auto& model = *f.qml.manager->getModelManager();
    const auto near_model = f.addModel("near selection", 1);
    for (int i = 0; i < 16; ++i)
        f.addModel("between " + std::to_string(i), 1);
    const auto far_model = f.addModel("far selection", 1);
    const auto near_id = model.modelById(near_model)->componentIds().front();
    const auto far_id = model.modelById(far_model)->componentIds().front();
    REQUIRE(f.tree->refresh());
    REQUIRE(QMetaObject::invokeMethod(f.view, "collapseRecursively", Q_ARG(int, -1)));
    f.settle();
    const auto near = f.componentIndex(near_id);
    const auto far = f.componentIndex(far_id);
    REQUIRE(f.rowOf(near) == -1);
    REQUIRE(f.rowOf(far) == -1);
    const auto initial_scroll = f.view->property("contentY").toReal();

    // 同一批新增项换序，定位仍由最小的新增 ID 决定。
    REQUIRE(near_id < far_id);
    for (const auto& batch : { QList<Index> { near_id, far_id }, QList<Index> { far_id, near_id } }) {
        f.publish(ElementEnum::Component, batch);
        REQUIRE(waitForCondition([&] { return f.isRowVisible(near); }));
        CHECK(f.selection->isSelected(far));
        CHECK(f.rowOf(far) == -1);
        f.publish(ElementEnum::Component, {});
    }

    f.publish(ElementEnum::Component, { near_id });
    const QList<Index> both { far_id, near_id, -1, 1000000 };
    f.publish(ElementEnum::Component, both);
    REQUIRE(waitForCondition([&] { return f.isRowVisible(far); }));
    REQUIRE(f.selection->selectedIndexes().size() == 2);
    CHECK(f.selection->isSelected(near));
    CHECK(f.selection->isSelected(far));

    // 手动折叠 Far 并滚回 Near，只有下次新增才能再次展开 Far。
    REQUIRE(QMetaObject::invokeMethod(f.view, "collapseRecursively", Q_ARG(int, f.rowOf(far.parent()))));
    f.settle();
    REQUIRE(f.view->setProperty("contentY", initial_scroll));
    f.settle();
    REQUIRE(f.isRowVisible(near));
    const auto check_view = [&] {
        f.settle();
        CHECK(f.rowOf(far) == -1);
        CHECK(f.view->property("contentY").toReal() == initial_scroll);
    };
    int selection_changes = 0;
    QObject signal_context;
    QObject::connect(f.selection, &QItemSelectionModel::selectionChanged, &signal_context, [&] { ++selection_changes; });
    f.publish(ElementEnum::Component, both);
    f.publish(ElementEnum::Component, { near_id, far_id });
    check_view();
    CHECK(selection_changes == 0);

    // 手动选 Near 只改变树的高亮，视口随后取消 Near 依然是纯减选。
    f.clickRow(near);
    f.publish(ElementEnum::Component, { far_id });
    CHECK(f.selection->selectedIndexes() == QModelIndexList { far });
    CHECK(f.selection->currentIndex() == near);
    check_view();
    f.publish(ElementEnum::Component, {});
    CHECK_FALSE(f.selection->hasSelection());
    check_view();
}

TEST_CASE("Actual QML permits only single-row commands for viewport selection", "[QML][tree][viewport-selection]")
{
    application();
    ViewportTreeFixture f;
    auto& model = *f.qml.manager->getModelManager();
    const auto model_id = f.addModel("command targets", 3);
    const auto ids = model.modelById(model_id)->componentIds();
    REQUIRE(f.tree->refresh());
    f.expandAll();
    const auto first = f.componentIndex(ids[0]);
    const auto second = f.componentIndex(ids[1]);
    const auto third = f.componentIndex(ids[2]);
    auto* undo = f.qml.manager->getUndoStackAdaptor();
    REQUIRE(undo);
    const auto seed_label = undo->undoLabel();
    auto* node_menu = f.qml.tree->findChild<QObject*>("objectTreeNodeMenu");
    auto* blank_menu = f.qml.tree->findChild<QObject*>("blankContextMenu");
    REQUIRE(node_menu);
    REQUIRE(blank_menu);

    SECTION("only the selected viewport row opens its menu")
    {
        f.publish(ElementEnum::Component, { ids[1] });
        REQUIRE(f.selection->selectedIndexes() == QModelIndexList { second });
        f.clickRow(first, Qt::RightButton);
        REQUIRE(blank_menu->property("visible").toBool());
        CHECK_FALSE(node_menu->property("visible").toBool());
        REQUIRE(QMetaObject::invokeMethod(blank_menu, "close"));
        REQUIRE(waitForCondition([&] { return !blank_menu->property("visible").toBool(); }));
        f.clickRow(second, Qt::RightButton);
        REQUIRE(node_menu->property("visible").toBool());
        auto* delete_item = f.qml.tree->findChild<QObject*>("objectTreeDeleteAction");
        REQUIRE(delete_item);
        REQUIRE(QMetaObject::invokeMethod(delete_item, "triggered"));
    }
    SECTION("Delete uses the viewport snapshot that just reached the GUI")
    {
        f.clickRow(first);
        REQUIRE(f.selection->selectedIndexes() == QModelIndexList { first });
        REQUIRE(f.host.activeFocusItem() == f.view);
        f.publish(ElementEnum::Component, { ids[1] });
        REQUIRE(f.selection->selectedIndexes() == QModelIndexList { second });
        CHECK(f.selection->currentIndex() == first);
        f.pressDelete();
    }
    SECTION("multi-selection exposes no row menu and Delete is a no-op")
    {
        f.publish(ElementEnum::Component, { ids[0], ids[1] });
        REQUIRE(f.selection->selectedIndexes().size() == 2);
        for (const auto& index : { first, second }) {
            const auto* delegate = f.delegateAt(index);
            REQUIRE(delegate);
            CHECK(delegate->property("selected").toBool());
        }
        const auto check_global_menu = [&] {
            REQUIRE(blank_menu->property("visible").toBool());
            CHECK_FALSE(node_menu->property("visible").toBool());
            REQUIRE(QMetaObject::invokeMethod(blank_menu, "close"));
            REQUIRE(waitForCondition([&] { return !blank_menu->property("visible").toBool(); }));
        };
        f.clickRow(first, Qt::RightButton);
        check_global_menu();
        f.clickRow(third, Qt::RightButton);
        check_global_menu();
        f.clickBlank(Qt::RightButton);
        check_global_menu();
        f.view->forceActiveFocus();
        f.pressDelete();
        for (const auto id : ids)
            CHECK(model.findComponent(id));
        CHECK(undo->undoLabel() == seed_label);
        CHECK(f.selection->selectedIndexes().size() == 2);
        return;
    }
    CHECK(model.findComponent(ids[0]));
    CHECK_FALSE(model.findComponent(ids[1]));
    CHECK(model.findComponent(ids[2]));
    REQUIRE(undo->undoLabel() != seed_label);
    undo->undo();
    CHECK(model.findComponent(ids[1]));
    CHECK(undo->undoLabel() == seed_label);
}
