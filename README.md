# Voidraxed v1.0.0

Mod de Geode para Geometry Dash 2.2091 en Android: crea layouts y decora niveles con IA.

**Estado:** todavia no se ha compilado ni probado.

## Funciones
- Ventana flotante en el editor (boton VX).
- Layout a partir de una imagen o una descripcion.
- Decoracion por capas: figuras, resplandores, engranes, montanas y contornos.
- Boton para deshacer lo ultimo que hizo la IA.

## Compilar (desde el celular)
1. Sube a GitHub: mod.json, CMakeLists.txt, main.cpp, about.md, changelog.md y README.md.
2. Crea `.github/workflows/build.yml` y pega el contenido de `build.yml`.
3. En Actions descarga `mod-geode`.

## Instalar
Copia el `.geode` a `Android/media/com.geode.launcher/game/geode/mods/` y reinicia el juego.

## Configurar
En los ajustes del mod pon tu API Key de Google AI Studio.
`Grosor de franja`: menos da mas detalle, pero mas lag.

## Usar
1. Mueve la camara del editor a donde quieres la escena.
2. Toca VX, escribe tu idea o elige una imagen.
3. Toca Layout o Decorar.

Prueba primero en una copia de tu nivel.
