# upload-sd (ESP32 + microSD)

Proyecto dedicado a cargar archivos WAV a la microSD por WiFi, sin motor de audio.

## Pines microSD (SPI)

- CS -> GPIO33
- SCK -> GPIO25
- MOSI -> GPIO26
- MISO -> GPIO34
- VCC -> 3V3
- GND -> GND

## Configuracion WiFi

Antes de compilar en un equipo nuevo, copia `src/wifi_config.example.h` como
`src/wifi_config.h` y modifica el nombre y la contrasena de la red WiFi. La
contrasena debe tener entre 8 y 63 caracteres; reemplaza la contrasena de
ejemplo por una propia. El archivo `src/wifi_config.h` queda fuera de Git para
no publicar tus credenciales.

PlatformIO descargara la plataforma y el framework necesarios al compilar; la
carpeta generada `.pio` no se incluye en el repositorio.

## Uso

1. Flashear firmware en la ESP32.
2. La ESP32 crea un AP:
   - El nombre y la contrasena son los definidos en `src/wifi_config.h`.
3. Abrir `http://192.168.4.1` en navegador.
4. Subir WAV PCM 16-bit, 44100 Hz, mono o stereo, con cualquier nombre `.wav`.
5. El archivo se valida y se guarda en la raiz de la SD conservando su nombre.
6. La pagina muestra un visor de archivos presentes en la SD.
7. Puedes borrar archivos desde el boton Borrar en cada fila.

## Notas de formato

- Solo se aceptan archivos `.wav`.
- Se acepta WAV PCM clasico y WAV extensible (siempre 16-bit, 44.1 kHz, mono/stereo).

## Detalles mostrados por archivo

- Nombre y tamano.
- Tipo detectado (`wav` u otro archivo binario).
- Para WAV validos: canales, sample rate, bits por muestra y duracion estimada.

## Compilar

```powershell
pio run
```

## Subir (ejemplo COM3)

```powershell
pio run -t upload --upload-port COM3
```
