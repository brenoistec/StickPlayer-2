# StickPlayer 🎵

Um mini ecrã e comando para o Spotify, feito num **M5Stack StickS3** (ESP32-S3).

Mostra a música que está a tocar na tua conta do Spotify, em qualquer dispositivo (computador, telemóvel, coluna), e permite controlá-la com os botões do Stick.

<p align="center">
  <img src="imagens/stickplayer.jpg" alt="StickPlayer no ecrã inicial" width="48%">
  <img src="imagens/stickplayer-lado.jpg" alt="Lateral do StickS3 com o botão lateral" width="48%">
</p>

## Funcionalidades

- **Música a tocar:** capa do álbum, nome (desliza se for comprido), artista, barra de progresso e tempos.
- **Controlo com os botões:**
  | Botão | Ação |
  |---|---|
  | Azul (frente), 1 clique | Play / pausa |
  | Azul (frente), 2 cliques | Música anterior |
  | Lateral | Próxima música |
- **Animação fluida:** o ecrã e a rede correm em núcleos diferentes do ESP32-S3, por isso os pedidos ao Spotify não congelam a animação.
- **Poupança de bateria:** o ecrã escurece ao fim de 30 s sem atividade e apaga-se ao fim de 2 min. Também pergunta menos vezes ao Spotify quando a música está em pausa ou o ecrã apagado. O primeiro toque com o ecrã apagado só o acorda.
- **HTTPS verificado:** o Stick só fala com servidores com certificado válido do Spotify.
- **Login sem Client Secret:** usa OAuth com PKCE; o Stick renova o acesso sozinho.

## Material necessário

- M5Stack **StickS3**
- Conta **Spotify Premium** (a API só permite controlar a reprodução em contas Premium)
- Rede Wi-Fi de **2,4 GHz** (o ESP32 não suporta 5 GHz)
- [VS Code](https://code.visualstudio.com/) com a extensão [PlatformIO](https://platformio.org/)
- Python 3

## Como instalar

### 1. Criar a app no Spotify

1. Vai a [developer.spotify.com/dashboard](https://developer.spotify.com/dashboard) e clica em **Create app**.
2. Em **Redirect URIs**, adiciona `http://127.0.0.1:8888/callback` e clica em **Add**.
3. Em **APIs used**, escolhe **Web API**.
4. Guarda o **Client ID**.

### 2. Obter o refresh token

Na pasta do projeto, corre:

```bash
python3 ferramentas/get_token.py
```

O script pede o Client ID, abre o browser para autorizares a app e mostra o **refresh token** no terminal.

> No macOS, se aparecer o erro `CERTIFICATE_VERIFY_FAILED`, corre primeiro o `Install Certificates.command` que está na pasta do Python em Aplicações.

### 3. Preencher os segredos

Copia `src/secrets_example.h` para `src/secrets.h` e preenche o nome e a password do Wi-Fi, o Client ID e o refresh token.

O `secrets.h` está no `.gitignore` e nunca é publicado.

### 4. Enviar para o Stick

1. Abre a pasta do projeto no VS Code.
2. Liga o Stick por USB e põe-no em **modo de download**: mantém o botão de ligar carregado até o LED verde piscar.
3. Clica em **Upload** (→) na barra do PlatformIO.
4. No fim, carrega uma vez no botão de ligar para reiniciar.

## Problemas comuns

| No ecrã | Solução |
|---|---|
| `Wi-Fi falhou` | Confirma que a rede é de 2,4 GHz e que a password está certa. |
| `Erro token 400` | O refresh token expirou ou foi revogado. Corre o `get_token.py` outra vez e faz upload. |
| `Ligacao segura falhou` | Os certificados mudaram. Regenera-os (ver abaixo) e faz upload. |
| `Abre o Spotify num dispositivo` | Não há nenhum leitor do Spotify ativo para controlar. |

### Regenerar os certificados

```bash
cd src
python3 ../ferramentas/gerar_certificados.py
```

Liga-se aos servidores do Spotify, descobre os certificados raiz que usam e reescreve o `src/certificados.h`.

## Estrutura do projeto

```
StickPlayer/
├── platformio.ini            configuração da placa e bibliotecas
├── src/
│   ├── main.cpp              o programa do Stick
│   ├── certificados.h        certificados raiz do Spotify (HTTPS)
│   └── secrets_example.h     modelo para o secrets.h
└── ferramentas/
    ├── get_token.py          login no Spotify (PKCE) → refresh token
    └── gerar_certificados.py gera o certificados.h
```

## Bibliotecas

- [M5Unified](https://github.com/m5stack/M5Unified): ecrã, botões e bateria
- [M5PM1](https://github.com/m5stack/M5PM1): gestão de energia do StickS3
- [ArduinoJson](https://arduinojson.org/): leitura das respostas da API

Este projeto não é afiliado ao Spotify.
