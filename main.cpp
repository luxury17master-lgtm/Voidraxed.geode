#include <Geode/Geode.hpp>
#include <Geode/modify/EditorUI.hpp>
#include <Geode/ui/TextInput.hpp>
#include <Geode/ui/NineSlice.hpp>
#include <Geode/utils/async.hpp>
#include <Geode/utils/base64.hpp>
#include <Geode/utils/file.hpp>
#include <Geode/utils/web.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <random>
#include <set>

using namespace geode::prelude;

namespace {

// ---------- Configuracion ----------
constexpr int MAX_OBJECTS = 25000;
// Canales de color que usa el mod (cambialos si tu nivel ya los ocupa)
constexpr int CH_BLOCK = 990, CH_OUTLINE = 991, CH_GLOW = 992, CH_DECO = 993;
constexpr int CH_BG = 1000, CH_GROUND = 1001;
// IDs de objetos de decoracion (verificalos y cambialos a tu gusto)
constexpr int ID_OUTLINE = 467;
constexpr int ID_GLOW = 503;
constexpr int ID_FILL = 211; // cuadro solido que se estira para dibujar
constexpr int CH_ART = 970;  // 970-977 arte, 980-987 resplandor

// tipo que responde la IA -> {id de GD, ajuste vertical dentro de la celda}
struct Piece { int id; float dy; };
std::map<std::string, Piece> const PIECES = {
    {"block", {1, 0}}, {"spike", {8, 0}}, {"small_spike", {39, -8}},
    {"slab_top", {40, 8}}, {"slab_bottom", {40, -8}},
    {"yellow_orb", {36, 0}}, {"pink_orb", {141, 0}}, {"blue_orb", {84, 0}},
    {"yellow_pad", {35, -13}}, {"pink_pad", {140, -13}}, {"blue_pad", {67, -12}},
    {"cube_portal", {12, 0}}, {"ship_portal", {13, 0}}, {"ball_portal", {47, 0}},
    {"ufo_portal", {111, 0}}, {"wave_portal", {660, 0}}, {"robot_portal", {745, 0}},
    {"spider_portal", {1331, 0}}, {"swing_portal", {1933, 0}},
    {"gravity_down", {10, 0}}, {"gravity_up", {11, 0}},
    {"speed_05", {200, 0}}, {"speed_1", {201, 0}}, {"speed_2", {202, 0}},
    {"speed_3", {203, 0}}, {"speed_4", {1334, 0}},
    {"saw", {88, 0}}, {"coin", {1329, 0}},
};

// decoraciones permitidas -> mitad aproximada de su altura
std::map<int, float> const DECOS = {
    {15, 30.f}, {16, 22.f}, {17, 15.f}, {41, 15.f},
    {50, 15.f}, {51, 15.f}, {52, 15.f},
    {85, 45.f}, {86, 30.f}, {87, 22.f},
    {129, 30.f}, {130, 30.f}, {131, 30.f},
};

// ---------- Estado ----------
async::TaskHolder<web::WebResponse> s_request;
bool s_busy = false;
int s_session = 0; // cambia cada vez que se abre un editor
asp::fs::Path s_image;
bool s_hasImage = false;

std::vector<Ref<GameObject>> s_created;
std::vector<std::pair<Ref<GameObject>, int>> s_recolored;
std::map<int, ccColor3B> s_oldColors;
std::map<int, float> s_oldOpacity;
std::string s_text;

void notify(std::string const& text, NotificationIcon icon = NotificationIcon::Info) {
    Notification::create(text, icon, 3.f)->show();
}

void resetHistory() {
    s_created.clear();
    s_recolored.clear();
    s_oldColors.clear();
    s_oldOpacity.clear();
}

// ---------- Editor ----------
ColorAction* colorAction(LevelEditorLayer* lel, int channel) {
    auto manager = lel->m_effectManager;
    auto action = manager->getColorAction(channel);
    if (!action) {
        action = ColorAction::create();
        manager->setColorAction(action, channel);
    }
    return action;
}

void setColor(LevelEditorLayer* lel, int channel, ccColor3B color, bool blending = false, float opacity = 1.f) {
    auto action = colorAction(lel, channel);
    s_oldColors.try_emplace(channel, action->m_fromColor);
    action->m_color = color;
    action->m_fromColor = color;
    action->m_toColor = color;
    action->m_blending = blending;
    s_oldOpacity.try_emplace(channel, action->m_fromOpacity);
    action->m_fromOpacity = opacity;
    action->m_toOpacity = opacity;
    action->m_currentOpacity = opacity;
}

void place(LevelEditorLayer* lel, std::string const& data) {
    if (data.empty()) return;
    auto objects = lel->createObjectsFromString(data, true, true);
    if (!objects) return;
    for (auto obj : CCArrayExt<GameObject*>(objects)) {
        s_created.push_back(obj);
    }
}

void undo() {
    auto lel = GameManager::get()->m_levelEditorLayer;
    if (!lel) return;
    if (auto ui = lel->m_editorUI) ui->deselectAll();
    for (auto& obj : s_created) {
        // solo si el objeto sigue en el nivel
        if (lel->m_objects->containsObject(obj.data())) {
            lel->removeObject(obj.data(), true);
        }
    }
    for (auto& [obj, old] : s_recolored) {
        if (obj->m_baseColor) obj->m_baseColor->m_colorID = old;
    }
    for (auto& [channel, color] : s_oldColors) {
        auto action = colorAction(lel, channel);
        action->m_color = color;
        action->m_fromColor = color;
        action->m_toColor = color;
        float opacity = s_oldOpacity[channel];
        action->m_fromOpacity = opacity;
        action->m_toOpacity = opacity;
        action->m_currentOpacity = opacity;
    }
    resetHistory();
    notify("Deshecho", NotificationIcon::Success);
}

// ---------- Layout ----------
int buildLayout(LevelEditorLayer* lel, matjson::Value const& json) {
    float maxX = 0.f;
    for (auto obj : CCArrayExt<GameObject*>(lel->m_objects)) {
        maxX = std::max(maxX, obj->getPositionX());
    }
    // empieza despues de lo que ya exista
    int startCol = maxX > 0.f ? static_cast<int>(maxX / 30.f) + 6 : 10;

    std::string data;
    int count = 0;
    for (auto const& item : json["objects"]) {
        auto type = item["t"].asString().unwrapOr("");
        auto it = PIECES.find(type);
        if (it == PIECES.end()) continue;

        int x = std::clamp<int>(item["x"].asInt().unwrapOr(0), 0, 2000);
        int y = std::clamp<int>(item["y"].asInt().unwrapOr(0), 0, 60);
        int w = std::clamp<int>(item["w"].asInt().unwrapOr(1), 1, 200);
        int h = std::clamp<int>(item["h"].asInt().unwrapOr(1), 1, 40);

        for (int i = 0; i < w; i++) {
            for (int j = 0; j < h; j++) {
                if (count >= MAX_OBJECTS) break;
                data += fmt::format("1,{},2,{},3,{};", it->second.id,
                    (startCol + x + i) * 30 + 15,
                    (y + j) * 30 + 15 + it->second.dy);
                count++;
            }
        }
    }
    place(lel, data);
    return count;
}

// ---------- Decoracion ----------
ccColor3B readColor(matjson::Value const& v, ccColor3B fallback) {
    if (!v.isArray() || v.size() < 3) return fallback;
    auto channel = [&](size_t i) {
        return static_cast<GLubyte>(std::clamp<int>(v[i].asInt().unwrapOr(0), 0, 255));
    };
    return { channel(0), channel(1), channel(2) };
}

// ---------- Arte por capas (figuras que dibuja la IA) ----------
struct Painter {
    std::string data;
    int count = 0;
    float step = 6.f; // alto de cada franja de relleno

    // un cuadro estirado y girado
    void bar(float x, float y, float w, float h, float rot, int ch, int layer, int order) {
        if (count >= MAX_OBJECTS || w <= 0.f || h <= 0.f) return;
        data += fmt::format(
            "1,{},2,{:.2f},3,{:.2f},6,{:.2f},21,{},24,{},25,{},128,{:.3f},129,{:.3f},121,1,64,1,67,1;",
            ID_FILL, x, y, rot, ch, layer, order, w / 30.f, h / 30.f);
        count++;
    }

    void line(CCPoint a, CCPoint b, float width, int ch, int layer, int order) {
        float dx = b.x - a.x, dy = b.y - a.y;
        float length = std::sqrt(dx * dx + dy * dy);
        if (length < 0.5f) return;
        float rot = -std::atan2(dy, dx) * 57.29578f;
        bar((a.x + b.x) / 2, (a.y + b.y) / 2, length + width * .5f, width, rot, ch, layer, order);
    }

    void path(std::vector<CCPoint> const& pts, bool closed, float width, int ch, int layer, int order) {
        for (size_t i = 1; i < pts.size(); i++) line(pts[i - 1], pts[i], width, ch, layer, order);
        if (closed && pts.size() > 2) line(pts.back(), pts.front(), width, ch, layer, order);
    }

    // relleno de poligono por franjas horizontales
    void fill(std::vector<CCPoint> const& pts, int ch, int layer, int order) {
        if (pts.size() < 3) return;
        float low = pts[0].y, high = pts[0].y;
        for (auto const& p : pts) {
            low = std::min(low, p.y);
            high = std::max(high, p.y);
        }
        for (float y = low + step / 2; y < high; y += step) {
            std::vector<float> xs;
            for (size_t i = 0; i < pts.size(); i++) {
                auto a = pts[i], b = pts[(i + 1) % pts.size()];
                if ((a.y <= y) != (b.y <= y)) xs.push_back(a.x + (y - a.y) * (b.x - a.x) / (b.y - a.y));
            }
            std::sort(xs.begin(), xs.end());
            for (size_t i = 0; i + 1 < xs.size(); i += 2) {
                bar((xs[i] + xs[i + 1]) / 2, y, xs[i + 1] - xs[i], step + .5f, 0, ch, layer, order);
            }
        }
    }
};

std::vector<CCPoint> ring(float x, float y, float radius, int sides) {
    std::vector<CCPoint> pts;
    for (int i = 0; i < sides; i++) {
        float a = 6.28318f * i / sides;
        pts.push_back({x + radius * std::cos(a), y + radius * std::sin(a)});
    }
    return pts;
}

float number(matjson::Value const& v, float fallback, float low, float high) {
    return std::clamp<float>(v.asDouble().unwrapOr(fallback), low, high);
}

int paintArt(LevelEditorLayer* lel, matjson::Value const& theme, float levelMin, float levelMax) {
    if (!theme["art"].isArray()) return 0;

    // paleta: color normal y su version de resplandor (transparente y aditiva)
    int colors = std::min<int>(theme["palette"].size(), 8);
    if (colors == 0) return 0;
    for (int i = 0; i < colors; i++) {
        auto color = readColor(theme["palette"][i], {255, 0, 0});
        setColor(lel, CH_ART + i, color);
        setColor(lel, CH_ART + 10 + i, color, true, .22f);
    }

    // la escena se arma donde esta mirando la camara del editor
    auto win = CCDirector::get()->getWinSize();
    auto layerNode = lel->m_objectLayer;
    float zoom = std::max(layerNode->getScale(), .05f);
    float viewX = (win.width / 2 - layerNode->getPositionX()) / zoom;
    float viewY = (win.height / 2 - layerNode->getPositionY()) / zoom - 90.f;
    float originX = std::max(0.f, viewX - 450.f);
    float originY = std::max(0.f, viewY - 255.f);

    Painter painter;
    painter.step = static_cast<float>(Mod::get()->getSettingValue<int64_t>("detail"));

    int order = 0;
    for (auto const& shape : theme["art"]) {
        auto kind = shape["k"].asString().unwrapOr("");
        int slot = std::clamp<int>(shape["c"].asInt().unwrapOr(0), 0, colors - 1);
        int ch = CH_ART + slot;
        int depth = std::clamp<int>(shape["layer"].asInt().unwrapOr(1), 0, 2);
        int layer = depth == 0 ? -3 : depth == 1 ? -1 : 1;
        bool glow = shape["glow"].asBool().unwrapOr(false);
        float width = number(shape["w"], .2f, .05f, 40.f) * 30.f;
        order++;

        // los elementos de fondo se repiten a lo largo del nivel
        std::vector<float> offsets = {originX};
        if (shape["repeat"].asBool().unwrapOr(false)) {
            float start = std::min(levelMin, originX);
            float end = std::max(levelMax, originX + 900.f);
            offsets.clear();
            for (float x = start; x < end && offsets.size() < 12; x += 900.f) offsets.push_back(x);
        }

        for (float ox : offsets) {
            auto point = [&](float x, float y) {
                return CCPoint{ox + x * 30.f, originY + y * 30.f};
            };
            std::vector<CCPoint> pts;
            for (auto const& p : shape["pts"]) {
                if (p.size() < 2 || pts.size() >= 200) continue;
                pts.push_back(point(number(p[0], 0, -10, 40), number(p[1], 0, -5, 30)));
            }
            auto center = point(number(shape["x"], 0, -10, 40), number(shape["y"], 0, -5, 30));
            float radius = number(shape["r"], 1, .1f, 15.f) * 30.f;

            auto outline = [&](std::vector<CCPoint> const& p, bool closed, float size, int channel) {
                if (glow) {
                    painter.path(p, closed, size + 24.f, CH_ART + 10 + channel - CH_ART, layer, order - 1);
                    painter.path(p, closed, size + 10.f, CH_ART + 10 + channel - CH_ART, layer, order - 1);
                }
                painter.path(p, closed, size, channel, layer, order);
            };

            if (kind == "line") {
                outline(pts, shape["closed"].asBool().unwrapOr(false), width, ch);
            }
            else if (kind == "poly") {
                painter.fill(pts, ch, layer, order);
                if (glow) outline(pts, true, 3.f, ch);
            }
            else if (kind == "circle") {
                auto circle = ring(center.x, center.y, radius, 24);
                if (shape["fill"].asBool().unwrapOr(true)) {
                    painter.fill(circle, ch, layer, order);
                    if (glow) {
                        for (float grow : {1.4f, 1.9f, 2.5f}) {
                            painter.fill(ring(center.x, center.y, radius * grow, 24),
                                CH_ART + 10 + slot, layer, order - 1);
                        }
                    }
                }
                else outline(circle, true, width, ch);
            }
            else if (kind == "gear") {
                int teeth = std::clamp<int>(shape["teeth"].asInt().unwrapOr(10), 5, 24);
                std::vector<CCPoint> gear;
                for (int i = 0; i < teeth * 4; i++) {
                    float a = 6.28318f * i / (teeth * 4);
                    float d = (i % 4 < 2) ? radius : radius * .78f;
                    gear.push_back({center.x + d * std::cos(a), center.y + d * std::sin(a)});
                }
                outline(gear, true, 5.f, ch);
                outline(ring(center.x, center.y, radius * .45f, 20), true, 5.f, ch);
            }
            else if (kind == "mountain") {
                // triangulo relleno con ladrillos marcados
                float w = number(shape["wide"], 8, 1, 30) * 30.f;
                float h = number(shape["h"], 8, 1, 20) * 30.f;
                int edge = std::clamp<int>(shape["edge"].asInt().unwrapOr(slot), 0, colors - 1);
                CCPoint left = center, top = {center.x + w / 2, center.y + h}, right = {center.x + w, center.y};
                painter.fill({left, top, right}, ch, layer, order);
                int row = 0;
                for (float y = 0; y < h - 20.f; y += 20.f, row++) {
                    float inset = w / 2 * y / h;
                    painter.line({center.x + inset, center.y + y}, {center.x + w - inset, center.y + y},
                        1.5f, CH_ART + edge, layer, order + 1);
                    for (float x = center.x + inset + (row % 2) * 20.f; x < center.x + w - inset; x += 40.f) {
                        painter.line({x, center.y + y}, {x, center.y + y + 20.f}, 1.5f,
                            CH_ART + edge, layer, order + 1);
                    }
                }
                outline({left, top, right}, false, 4.f, CH_ART + edge);
            }
        }
    }
    place(lel, painter.data);
    return painter.count;
}

int decorate(LevelEditorLayer* lel, matjson::Value const& theme) {
    CCArray* source = lel->m_objects;
    if (auto ui = lel->m_editorUI) {
        auto selected = ui->getSelectedObjects();
        if (selected && selected->count() > 0) source = selected;
    }

    // celdas de la cuadricula que tienen bloques
    std::set<std::pair<int, int>> cells;
    std::vector<GameObject*> solids;
    for (auto obj : CCArrayExt<GameObject*>(source)) {
        if (obj->m_objectType != GameObjectType::Solid) continue;
        solids.push_back(obj);
        if (obj->m_objectID == 40) continue; // los slabs no llevan contorno
        int cx = static_cast<int>(std::floor(obj->getPositionX() / 30.f));
        int cy = static_cast<int>(std::floor((obj->getPositionY() - 90.f) / 30.f));
        cells.insert({cx, cy});
    }
    float levelMin = 0.f, levelMax = 0.f;
    for (auto const& [cx, cy] : cells) {
        levelMax = std::max(levelMax, cx * 30.f);
    }

    setColor(lel, CH_BG, readColor(theme["bg"], {20, 20, 60}));
    setColor(lel, CH_GROUND, readColor(theme["ground"], {10, 10, 40}));
    setColor(lel, CH_BLOCK, readColor(theme["block"], {0, 0, 0}));
    setColor(lel, CH_OUTLINE, readColor(theme["outline"], {255, 255, 255}));
    setColor(lel, CH_GLOW, readColor(theme["glow"], {0, 200, 255}), true);
    setColor(lel, CH_DECO, readColor(theme["deco"], {120, 120, 255}));

    for (auto obj : solids) {
        if (!obj->m_baseColor) continue;
        s_recolored.push_back({obj, obj->m_baseColor->m_colorID});
        obj->m_baseColor->m_colorID = CH_BLOCK;
    }

    std::string data;
    int count = 0;
    // 121 = sin colision (no touch), 24 = capa Z
    auto add = [&](int id, float x, float y, int channel, int layer, float scale, int rot) {
        if (count >= MAX_OBJECTS) return;
        data += fmt::format("1,{},2,{},3,{},6,{},21,{},24,{},32,{},121,1;",
            id, x, y, rot, channel, layer, scale);
        count++;
    };

    bool outline = theme["outline_on"].asBool().unwrapOr(true);
    bool glow = theme["glow_on"].asBool().unwrapOr(true);
    int minX = cells.empty() ? 0 : 1 << 30, maxX = 0, maxY = 0;

    for (auto const& [cx, cy] : cells) {
        minX = std::min(minX, cx);
        maxX = std::max(maxX, cx);
        maxY = std::max(maxY, cy);
        float x = cx * 30.f + 15, y = cy * 30.f + 15;
        // solo en los lados expuestos: arriba, derecha, abajo, izquierda
        int const sides[4][3] = {{0, 1, 0}, {1, 0, 90}, {0, -1, 180}, {-1, 0, 270}};
        for (auto const& s : sides) {
            if (cells.contains({cx + s[0], cy + s[1]})) continue;
            if (outline) add(ID_OUTLINE, x, y, CH_OUTLINE, 3, 1.f, s[2]);
            if (glow) add(ID_GLOW, x, y, CH_GLOW, -1, 1.f, s[2]);
        }
    }

    std::mt19937 rng(std::random_device{}());
    for (auto const& rule : theme["rules"]) {
        int id = rule["id"].asInt().unwrapOr(0);
        auto it = DECOS.find(id);
        if (it == DECOS.end()) continue;
        auto anchor = rule["anchor"].asString().unwrapOr("");
        int every = std::clamp<int>(rule["every"].asInt().unwrapOr(6), 2, 100);
        float scale = std::clamp<float>(rule["scale"].asDouble().unwrapOr(1.0), 0.3, 3.0);
        float half = it->second * scale;

        if (anchor == "background") {
            std::uniform_int_distribution<int> height(2, maxY + 8);
            for (int cx = minX; cx <= maxX; cx += every) {
                add(id, cx * 30.f + 15, height(rng) * 30.f + 15, CH_DECO, -3, scale, 0);
            }
            continue;
        }
        int dir = anchor == "below_block" ? -1 : 1;
        int i = 0;
        for (auto const& [cx, cy] : cells) {
            if (cells.contains({cx, cy + dir}) || (dir < 0 && cy == 0)) continue;
            if (i++ % every != 0) continue;
            add(id, cx * 30.f + 15, cy * 30.f + 15 + dir * (15 + half), CH_DECO, -1, scale, 0);
        }
    }

    place(lel, data);
    return count + paintArt(lel, theme, levelMin, levelMax);
}

// ---------- IA ----------
std::string layoutPrompt() {
    std::string types;
    for (auto const& [name, _] : PIECES) types += name + " ";
    return "Eres un creador de layouts de Geometry Dash. Responde SOLO JSON: "
        "{\"objects\":[{\"t\":\"block\",\"x\":0,\"y\":0,\"w\":3,\"h\":1}]}. "
        "x = columna desde 0, y = fila desde 0 (suelo), w y h = repetir (opcionales). "
        "Tipos validos: " + types + ". "
        "Si hay imagen, copia su estructura lo mas fiel posible, celda por celda. "
        "Si no, crea un layout jugable: el cubo salta maximo 3 bloques de largo y "
        "2 de alto, y no pongas mas de 3 spikes seguidos. Pedido del usuario: ";
}

std::string decoPrompt() {
    return R"(Eres un decorador experto de Geometry Dash, nivel featured/epic.
Analiza el pedido y la imagen (composicion, silueta principal, colores, luces) y
responde SOLO JSON con esta forma:
{"bg":[r,g,b],"ground":[r,g,b],"block":[r,g,b],"outline":[r,g,b],"glow":[r,g,b],
"deco":[r,g,b],"outline_on":true,"glow_on":true,
"rules":[{"id":41,"anchor":"below_block","every":4,"scale":1.0}],
"palette":[[r,g,b]],
"art":[
{"k":"poly","pts":[[x,y]],"c":0,"layer":1},
{"k":"line","pts":[[x,y]],"closed":false,"w":0.3,"c":1,"layer":2,"glow":true},
{"k":"circle","x":15,"y":10,"r":0.6,"fill":true,"c":2,"layer":2,"glow":true},
{"k":"gear","x":6,"y":5,"r":2,"teeth":10,"c":3,"layer":0,"repeat":true},
{"k":"mountain","x":0,"y":0,"wide":9,"h":11,"c":4,"edge":5,"layer":0,"repeat":true}
]}
Lienzo: 30 de ancho por 17 de alto en bloques, y=0 abajo. palette: hasta 8 colores,
"c" es su indice. layer 0=fondo lejano (oscuro), 1=medio, 2=frente (brillante).
Dibuja en orden de atras hacia adelante. repeat=true solo para fondo que se repite.
Usa de 60 a 160 figuras: la figura protagonista (monstruo, rostro, etc.) con muchos
poligonos y detalles (cuernos, ojos, dientes, grietas, marcas), y detras montanas,
engranes, ladrillos y destellos. Contrasta luces y sombras.
anchor: above_block, below_block o background. ids validos: 15,16,17,41,50,51,52,
85,86,87,129,130,131. Pedido del usuario: )";
}

void askAI(std::string const& userText, bool isDeco) {
    if (s_busy) return notify("La IA sigue trabajando...");

    auto key = Mod::get()->getSettingValue<std::string>("api-key");
    auto model = Mod::get()->getSettingValue<std::string>("model");
    if (key.empty()) return notify("Pon tu API Key en los ajustes del mod", NotificationIcon::Error);
    if (userText.empty() && !s_hasImage) {
        return notify("Escribe algo o elige una imagen", NotificationIcon::Warning);
    }

    std::vector<matjson::Value> parts;
    parts.push_back(matjson::makeObject({
        {"text", (isDeco ? decoPrompt() : layoutPrompt()) + userText}
    }));

    if (s_hasImage) {
        auto read = file::readBinary(s_image);
        if (!read) return notify("No pude leer la imagen", NotificationIcon::Error);
        auto bytes = std::move(read).unwrap();
        if (bytes.size() < 12 || bytes.size() > 8 * 1024 * 1024) {
            return notify("La imagen debe pesar menos de 8 MB", NotificationIcon::Error);
        }
        std::string mime = bytes[0] == 0x89 ? "image/png"
            : bytes[0] == 0xFF ? "image/jpeg" : "image/webp";
        parts.push_back(matjson::makeObject({
            {"inline_data", matjson::makeObject({
                {"mime_type", mime},
                {"data", base64::encode(bytes, base64::Base64Variant::Normal)}
            })}
        }));
    }

    auto body = matjson::makeObject({
        {"contents", std::vector<matjson::Value>{ matjson::makeObject({{"parts", parts}}) }},
        {"generationConfig", matjson::makeObject({
            {"responseMimeType", "application/json"},
            {"thinkingConfig", matjson::makeObject({{"thinkingLevel", isDeco ? "high" : "low"}})}
        })}
    });

    web::WebRequest req;
    req.header("x-goog-api-key", key);
    req.bodyJSON(body);
    req.timeout(asp::Duration::fromSecs(240));

    s_busy = true;
    int session = s_session;
    notify(isDeco ? "Decorando..." : "Construyendo layout...", NotificationIcon::Loading);

    s_request.spawn(
        req.post("https://generativelanguage.googleapis.com/v1beta/models/" + model + ":generateContent"),
        [session, isDeco](web::WebResponse res) {
            s_busy = false;
            auto lel = GameManager::get()->m_levelEditorLayer;
            if (!lel || session != s_session) return; // saliste del editor

            if (!res.ok()) {
                log::error("IA {}: {}", res.code(), res.string().unwrapOr(""));
                return notify(fmt::format("Error de la IA ({}). Revisa key y modelo", res.code()),
                    NotificationIcon::Error);
            }
            auto root = res.json().unwrapOr(matjson::Value());
            std::string text;
            for (auto const& part : root["candidates"][0]["content"]["parts"]) {
                if (!part["thought"].asBool().unwrapOr(false)) {
                    text += part["text"].asString().unwrapOr("");
                }
            }
            auto parsed = matjson::parse(text);
            if (!parsed) return notify("La IA respondio mal, intenta otra vez", NotificationIcon::Error);

            auto json = std::move(parsed).unwrap();
            resetHistory();
            int count = isDeco ? decorate(lel, json) : buildLayout(lel, json);
            if (count == 0) {
                return notify(isDeco ? "La IA no genero decoracion" : "No salio ningun objeto",
                    NotificationIcon::Warning);
            }
            notify(fmt::format("Listo: {} objetos", count), NotificationIcon::Success);
        }
    );
}

// ---------- Ventana flotante ----------
constexpr int PANEL_PRIORITY = -500;
constexpr float PANEL_W = 270.f, PANEL_H = 160.f;
CCPoint s_panelPos = {-1.f, -1.f};

class FloatingPanel : public CCLayer {
protected:
    TextInput* m_input = nullptr;
    CCLabelBMFont* m_imageLabel = nullptr;
    CCMenu* m_menu = nullptr;
    CCPoint m_grab;

    bool init() override {
        if (!CCLayer::init()) return false;
        this->ignoreAnchorPointForPosition(false);
        this->setAnchorPoint({.5f, .5f});
        this->setContentSize({PANEL_W, PANEL_H});

        auto bg = NineSlice::create("GJ_square01.png");
        bg->setContentSize({PANEL_W, PANEL_H});
        bg->setPosition({PANEL_W / 2, PANEL_H / 2});
        this->addChild(bg);

        auto title = CCLabelBMFont::create("Voidraxed", "goldFont.fnt");
        title->setScale(.6f);
        title->setPosition({PANEL_W / 2, PANEL_H - 17});
        this->addChild(title);

        m_input = TextInput::create(240.f, "Describe lo que quieres", "chatFont.fnt");
        m_input->setCommonFilter(CommonFilter::Any);
        m_input->setMaxCharCount(400);
        m_input->setString(s_text);
        m_input->setPosition({PANEL_W / 2, 108});
        this->addChild(m_input);

        m_imageLabel = CCLabelBMFont::create("", "chatFont.fnt");
        m_imageLabel->setPosition({PANEL_W / 2, 83});
        this->addChild(m_imageLabel);
        this->refresh();

        m_menu = CCMenu::create();
        m_menu->setPosition({0, 0});
        this->addChild(m_menu);
        this->addButton("Imagen", menu_selector(FloatingPanel::onImage), {80, 58});
        this->addButton("Quitar img", menu_selector(FloatingPanel::onClearImage), {185, 58});
        this->addButton("Layout", menu_selector(FloatingPanel::onLayout), {48, 24});
        this->addButton("Decorar", menu_selector(FloatingPanel::onDecorate), {130, 24});
        this->addButton("Deshacer", menu_selector(FloatingPanel::onUndo), {218, 24});
        this->addButton("X", menu_selector(FloatingPanel::onHide), {PANEL_W - 18, PANEL_H - 17});

        this->setTouchEnabled(true);
        return true;
    }

    void addButton(char const* text, SEL_MenuHandler callback, CCPoint pos) {
        auto sprite = ButtonSprite::create(text);
        sprite->setScale(.6f);
        auto button = CCMenuItemSpriteExtra::create(sprite, this, callback);
        button->setPosition(pos);
        m_menu->addChild(button);
    }

    // recibe toques antes que el editor, para poder arrastrarla
    void registerWithTouchDispatcher() override {
        CCDirector::get()->getTouchDispatcher()->addTargetedDelegate(this, PANEL_PRIORITY, true);
    }

    bool ccTouchBegan(CCTouch* touch, CCEvent*) override {
        if (!this->isVisible()) return false;
        auto local = this->convertToNodeSpace(touch->getLocation());
        if (!CCRect{0, 0, PANEL_W, PANEL_H}.containsPoint(local)) return false;
        m_grab = this->getPosition() - this->getParent()->convertToNodeSpace(touch->getLocation());
        return true;
    }

    void ccTouchMoved(CCTouch* touch, CCEvent*) override {
        auto pos = this->getParent()->convertToNodeSpace(touch->getLocation()) + m_grab;
        auto win = CCDirector::get()->getWinSize();
        pos.x = std::clamp(pos.x, 40.f, win.width - 40.f);
        pos.y = std::clamp(pos.y, 20.f, win.height - 20.f);
        this->setPosition(pos);
        s_panelPos = pos;
    }

    void refresh() {
        m_imageLabel->setString(s_hasImage ? "Imagen lista" : "Sin imagen");
        m_imageLabel->setScale(.65f);
    }

    void onImage(CCObject*) {
        file::FilePickOptions options;
        options.filters = {{ "Imagenes", { "*.png", "*.jpg", "*.jpeg", "*.webp" } }};
        async::spawn(
            file::pick(file::PickMode::OpenFile, options),
            [self = Ref<FloatingPanel>(this)](file::PickResult result) {
                if (!result) return notify("No pude abrir el selector", NotificationIcon::Error);
                auto path = std::move(result).unwrap();
                if (!path) return; // cancelado
                s_image = *path;
                s_hasImage = true;
                self->refresh();
            }
        );
    }

    void onClearImage(CCObject*) {
        s_hasImage = false;
        this->refresh();
    }

    void onLayout(CCObject*) { s_text = m_input->getString(); askAI(s_text, false); }
    void onDecorate(CCObject*) { s_text = m_input->getString(); askAI(s_text, true); }
    void onUndo(CCObject*) { undo(); }
    void onHide(CCObject*) {
        s_text = m_input->getString();
        this->removeFromParentAndCleanup(true);
    }

public:
    static FloatingPanel* create() {
        auto ret = new FloatingPanel();
        if (ret->init()) {
            ret->autorelease();
            return ret;
        }
        delete ret;
        return nullptr;
    }
};

} // namespace

class $modify(VoidEditorUI, EditorUI) {
    bool init(LevelEditorLayer* lel) {
        s_session++;
        s_busy = false;
        s_request.cancel();
        resetHistory();
        if (!EditorUI::init(lel)) return false;

        auto win = CCDirector::get()->getWinSize();
        auto menu = CCMenu::create();
        menu->setPosition({0, 0});
        auto sprite = ButtonSprite::create("VX");
        sprite->setScale(.7f);
        auto button = CCMenuItemSpriteExtra::create(
            sprite, this, menu_selector(VoidEditorUI::onVoidraxed));
        button->setPosition({30.f, win.height * .62f});
        menu->addChild(button);
        this->addChild(menu, 50);
        return true;
    }

    // abre o cierra la ventana flotante
    void onVoidraxed(CCObject*) {
        if (auto old = this->getChildByID("voidraxed-panel"_spr)) {
            old->removeFromParentAndCleanup(true);
            return;
        }
        auto panel = FloatingPanel::create();
        panel->setID("voidraxed-panel"_spr);
        auto win = CCDirector::get()->getWinSize();
        panel->setPosition(s_panelPos.x < 0 ? CCPoint{win.width / 2, win.height / 2} : s_panelPos);
        this->addChild(panel, 1000);
        geode::cocos::handleTouchPriority(panel, true);
    }
};
