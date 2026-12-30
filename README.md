# Audio Analyzer

App para Windows que mostra o sampling rate de todos os áudios de uma pasta e exporta o resultado para CSV.
É um único `.exe` em C++ (Win32), sem instalação nem dependências.

## Uso

1. Abra `AudioAnalyzer.exe` (pelo WSL: `./build/AudioAnalyzer.exe`).
2. Escolha a pasta em **Procurar…** ou cole o endereço. Caminhos do WSL (`/home/...`) funcionam se o `.exe` estiver dentro do WSL.
3. Clique em **Run** e, se quiser, em **Exportar CSV…**.

São analisados os arquivos que estão diretamente na pasta; subpastas são ignoradas.

Formatos: MP3/MP2, FLAC, WAV, AIFF, M4A/M4B (AAC, ALAC), AAC, OGG, Opus, Speex, WMA, APE, WavPack, DSF, CAF, MKA e WebM.

## Observações

- O app lê só os cabeçalhos, sem decodificar o áudio. Ele mostra o sampling rate **declarado** pelo arquivo e não detecta
  áudio convertido de uma qualidade menor (para isso é preciso ver o espectro, como no Spek).
- Opus sempre aparece como 48000 Hz, a taxa em que o formato é decodificado.
- Em `.aac` puro com HE-AAC, o valor pode ser metade do real, porque o cabeçalho só traz a taxa base.
- O CSV usa o separador de listas do Windows (`;` ou `,`), para o Excel abrir já em colunas.

## Requisitos

| Para | Precisa de |
|---|---|
| Rodar o app | Windows 10 (versão 1703) ou mais novo, 64 bits. Nada a instalar. |
| Compilar | Ubuntu ou WSL com CMake 3.16+, Make e MinGW-w64 (GCC com C++17) |
| Rodar os testes | Linux ou WSL com CMake, Make, `g++` e `ffmpeg` |

Para instalar tudo no Ubuntu/WSL:

```sh
sudo apt update
sudo apt install cmake make g++-mingw-w64-x86-64-posix g++ ffmpeg
```

## Build

Na raiz do projeto:

```sh
cmake -S . -B build -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64.cmake
cmake --build build
```

O executável fica em `build/AudioAnalyzer.exe`. Ele pode ser copiado sozinho para qualquer pasta do Windows.

## Testes

Os testes rodam no Linux, por isso usam uma pasta de build separada:

```sh
cmake -S . -B build-tests
cmake --build build-tests
ctest --test-dir build-tests --output-on-failure
```

Eles geram áudios com o `ffmpeg` em vários formatos e taxas e conferem o sampling rate detectado. A interface não é coberta.
