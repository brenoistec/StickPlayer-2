// StickPlayer - versao 8: HTTPS verificado
//
//  - O Stick so fala com servidores cujo certificado e assinado por uma
//    autoridade de confianca (lista em certificados.h). Protege contra
//    alguem na rede se fazer passar pelo Spotify e roubar o token.
//  - Acerta o relogio pela internet (NTP) no arranque, porque a validacao
//    dos certificados pode precisar da data certa.
//  - Se algo falhar, poe VERIFICAR_HTTPS = false para voltar ao modo antigo.
//
// StickPlayer - versao 7 (sem controlo de volume)
//
//  Botao azul, 1 clique  -> play / pausa
//  Botao azul, 2 cliques -> musica anterior
//  Botao lateral         -> proxima musica
//
//  Os avisos (erros dos comandos) ficam 4 s no ecra.
//
// ---------------------------------------------------------------------
// Passo 5: poupar bateria
//
// - Musica a tocar: ecra normal, pergunta ao Spotify a cada 3 s.
// - Em pausa / nada a tocar ha 30 s: ecra escurece, pergunta a cada 10 s.
// - Ao fim de 2 min sem atividade: ecra apaga, pergunta a cada 15 s.
// - Carregar num botao com o ecra escuro/apagado SO acorda o ecra
//   (nao manda pausa/proxima por engano).
// - Se a musica comecar a tocar noutro dispositivo, o ecra acorda sozinho.
//
// ---------------------------------------------------------------------
// Passo 4: animacao sem paragens (2 nucleos)
//
// O ESP32-S3 tem 2 nucleos:
//  - Nucleo 1 (loop normal do Arduino): desenha o ecra ~30x/s e le os botoes.
//  - Nucleo 0 (tarefa "rede"): fala com o Spotify (pedidos HTTPS lentos).
// Assim os pedidos ja nao congelam o marquee/barra.
// Os dados partilhados entre os dois sao protegidos por um "mutex" (trinco):
// so um nucleo de cada vez lhes pode mexer.
//
// --- descricao do passo 3 (visual) mantem-se: ---
//
//  Botao azul (BtnA)    -> play / pausa
//  Botao lateral (BtnB) -> proxima musica
//
// Novidades em relacao ao passo 2:
//  - capa do album (descarregada do Spotify, so quando a musica muda)
//  - nome da musica a deslizar (marquee) quando nao cabe
//  - letras mais bonitas (FreeSans) e cores do Spotify
//  - desenho num "sprite" (buffer em memoria) -> sem piscar
//  - acentos convertidos (e -> e) porque estas letras nao tem acentos
//  - bateria no canto

#include <M5Unified.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include "secrets.h"
#include "certificados.h"
#include <time.h>

const bool VERIFICAR_HTTPS = true;

void prepararCliente(WiFiClientSecure& c) {
  if (VERIFICAR_HTTPS) c.setCACert(RAIZES_CA);
  else c.setInsecure();
}

// ---------- sincronizacao entre nucleos ----------
SemaphoreHandle_t trinco;   // mutex recursivo
#define BLOQUEAR() xSemaphoreTakeRecursive(trinco, portMAX_DELAY)
#define LIBERTAR() xSemaphoreGiveRecursive(trinco)

enum Comando { NENHUM = 0, PAUSAR = 1, TOCAR = 2, PROXIMA = 3, ANTERIOR = 4 };
volatile int comandoPendente = NENHUM;   // botao -> tarefa de rede

// Aviso temporario (fica X segundos no ecra, mesmo que o Spotify responda)
String aviso = "";
unsigned long avisoAte = 0;

unsigned long ignorarCliquesAte = 0;     // depois de acordar o ecra

// ---------- poupanca de bateria (podes ajustar estes valores) ----------
const uint8_t BRILHO_NORMAL = 150;            // 0..255
const uint8_t BRILHO_BAIXO = 20;
const unsigned long TEMPO_ESCURECER = 30000;  // 30 s sem atividade
const unsigned long TEMPO_APAGAR = 120000;    // 2 min sem atividade

enum ModoEcra { ECRA_NORMAL = 0, ECRA_ESCURO = 1, ECRA_APAGADO = 2 };
volatile int modoEcra = ECRA_NORMAL;
unsigned long ultimaAtividade = 0;

// ---------- cores (definidas no setup) ----------
uint16_t VERDE, CINZA_TXT, CINZA_BARRA, FUNDO, LARANJA;

// ---------- ecra ----------
M5Canvas tela(&M5.Display);   // buffer do ecra inteiro (240x135)
M5Canvas capa(&M5.Display);   // capa do album (64x64)
const int TAM_CAPA = 64;
bool temCapa = false;

// ---------- estado Spotify ----------
Preferences prefs;
String refreshToken;
String accessToken;
unsigned long tokenExpiraEm = 0;

String idMusica = "";
String musica = "";
String artista = "";
String urlCapa = "";
bool aTocar = false;
long progressoMs = 0;
unsigned long momentoProgresso = 0;   // millis() em que recebemos o progressoMs
long duracaoMs = 1;
String estado = "A arrancar...";

const unsigned long INTERVALO_PEDIDO = 3000;

// ---------- marquee (texto a deslizar) ----------
int deslocamento = 0;
unsigned long inicioPausaMarquee = 0;
unsigned long ultimoPasso = 0;
const int ESPACO_MARQUEE = 40;

// =====================================================================
// Acentos: as letras FreeSans so tem ASCII, por isso convertemos UTF-8
// "Ele É" -> "Ele E", "Coração" -> "Coracao"
// =====================================================================
String semAcentos(const String& in) {
  // Tabela para U+00C0 ... U+00FF (bytes UTF-8: 0xC3 0x80 ... 0xC3 0xBF)
  static const char tabela[] =
    "AAAAAA" "A" "C" "EEEE" "IIII" "D" "N" "OOOOO" "x" "O" "UUUU" "Y" "T" "s"
    "aaaaaa" "a" "c" "eeee" "iiii" "d" "n" "ooooo" "/" "o" "uuuu" "y" "t" "y";

  String out;
  out.reserve(in.length());
  const uint8_t* p = (const uint8_t*)in.c_str();
  size_t n = in.length();
  size_t i = 0;
  while (i < n) {
    uint8_t c = p[i];
    if (c < 0x80) {                                   // ASCII normal
      out += (char)c;
      i++;
    } else if (c == 0xC3 && i + 1 < n) {              // letras acentuadas latinas
      out += tabela[p[i + 1] - 0x80];
      i += 2;
    } else if (c == 0xC2 && i + 1 < n && p[i + 1] == 0xA0) {  // espaco especial
      out += ' ';
      i += 2;
    } else if (c == 0xE2 && i + 2 < n && p[i + 1] == 0x80) {  // pontuacao tipografica
      switch (p[i + 2]) {
        case 0x98: case 0x99: out += '\''; break;     // ‘ ’
        case 0x9C: case 0x9D: out += '"'; break;      // “ ”
        case 0x93: case 0x94: out += '-'; break;      // – —
        case 0xA6: out += "..."; break;               // …
        default: out += '?';
      }
      i += 3;
    } else {                                          // outro alfabeto: '?'
      int len = 1;
      if ((c & 0xE0) == 0xC0) len = 2;
      else if ((c & 0xF0) == 0xE0) len = 3;
      else if ((c & 0xF8) == 0xF0) len = 4;
      out += '?';
      i += len;
    }
  }
  return out;
}

// Corta o texto com "..." se nao couber (usa a letra atual da 'tela')
String caber(const String& texto, int larguraMax) {
  if (tela.textWidth(texto) <= larguraMax) return texto;
  String t = texto;
  while (t.length() > 0 && tela.textWidth(t + "...") > larguraMax) t.remove(t.length() - 1);
  return t + "...";
}

String formatarTempo(long ms) {
  char b[12];
  snprintf(b, sizeof(b), "%ld:%02ld", ms / 60000, (ms / 1000) % 60);
  return String(b);
}

long progressoAgora() {
  long p = progressoMs;
  if (aTocar) p += millis() - momentoProgresso;
  if (p > duracaoMs) p = duracaoMs;
  return p;
}

// =====================================================================
// Desenho
// =====================================================================
void desenharBateria(int xDireita, int y) {
  int nivel = M5.Power.getBatteryLevel();
  if (nivel < 0) return;
  // corpo 18x9 + "biquinho"
  int x = xDireita - 21;
  tela.drawRoundRect(x, y, 18, 9, 2, CINZA_TXT);
  tela.fillRect(x + 18, y + 3, 2, 3, CINZA_TXT);
  int cheio = (14 * nivel) / 100;
  tela.fillRect(x + 2, y + 2, cheio, 5, nivel <= 20 ? TFT_RED : CINZA_TXT);
}

void ecraEspera() {
  // Icone: circulo verde com uma nota musical
  int cx = 120, cy = 45;
  tela.fillCircle(cx, cy, 24, VERDE);
  tela.fillCircle(cx - 8, cy + 9, 5, FUNDO);        // cabeca da nota 1
  tela.fillCircle(cx + 8, cy + 6, 5, FUNDO);        // cabeca da nota 2
  tela.fillRect(cx - 4, cy - 12, 3, 21, FUNDO);     // haste 1
  tela.fillRect(cx + 12, cy - 15, 3, 21, FUNDO);    // haste 2
  tela.fillTriangle(cx - 4, cy - 12, cx + 15, cy - 15, cx + 15, cy - 9, FUNDO);  // barra
  tela.fillTriangle(cx - 4, cy - 12, cx - 4, cy - 6, cx + 15, cy - 9, FUNDO);
  tela.setFont(&fonts::FreeSansBold9pt7b);
  tela.setTextColor(TFT_WHITE);
  tela.setTextDatum(top_center);
  tela.drawString("StickPlayer", 120, 80);

  tela.setFont(&fonts::Font2);
  tela.setTextColor(CINZA_TXT);
  tela.drawString(caber(estado, 230), 120, 104);
  tela.setTextDatum(top_left);
}

void ecraMusica() {
  const int xTexto = 8 + TAM_CAPA + 10;        // 82
  const int largTexto = 240 - xTexto - 8;      // 150

  // --- capa ---
  if (temCapa) {
    capa.pushSprite(&tela, 8, 10);
  } else {
    tela.fillRoundRect(8, 10, TAM_CAPA, TAM_CAPA, 6, CINZA_BARRA);
    tela.fillCircle(8 + TAM_CAPA / 2, 10 + TAM_CAPA / 2, 14, CINZA_TXT);
    tela.fillCircle(8 + TAM_CAPA / 2, 10 + TAM_CAPA / 2, 4, CINZA_BARRA);
  }

  // --- estado (A TOCAR / PAUSA) ---
  tela.setFont(&fonts::Font0);
  tela.setTextDatum(top_left);
  if (aTocar) {
    tela.setTextColor(VERDE);
    // 3 barrinhas tipo equalizador
    for (int k = 0; k < 3; k++) {
      int h = 3 + ((millis() / 150 + k * 2) % 6);
      tela.fillRect(xTexto + k * 4, 18 - h, 3, h, VERDE);
    }
    tela.drawString("A TOCAR", xTexto + 16, 11);
  } else {
    tela.setTextColor(LARANJA);
    tela.fillRect(xTexto, 10, 3, 9, LARANJA);
    tela.fillRect(xTexto + 5, 10, 3, 9, LARANJA);
    tela.drawString("PAUSA", xTexto + 16, 11);
  }
  desenharBateria(232, 10);

  // --- nome da musica (desliza se for comprido) ---
  tela.setFont(&fonts::FreeSansBold12pt7b);
  tela.setTextColor(TFT_WHITE);
  int largMusica = tela.textWidth(musica);
  const int yMusica = 30;
  if (largMusica <= largTexto) {
    tela.drawString(musica, xTexto, yMusica);
  } else {
    tela.setClipRect(xTexto, yMusica - 2, largTexto, 30);
    tela.drawString(musica, xTexto - deslocamento, yMusica);
    tela.drawString(musica, xTexto - deslocamento + largMusica + ESPACO_MARQUEE, yMusica);
    tela.clearClipRect();
  }

  // --- artista ---
  tela.setFont(&fonts::FreeSans9pt7b);
  tela.setTextColor(CINZA_TXT);
  tela.drawString(caber(artista, largTexto), xTexto, 58);

  // --- barra de progresso ---
  long prog = progressoAgora();
  const int xBarra = 8, yBarra = 92, largBarra = 224;
  int cheio = (int)((float)prog / (float)duracaoMs * largBarra);
  if (cheio > largBarra) cheio = largBarra;
  tela.fillRoundRect(xBarra, yBarra, largBarra, 4, 2, CINZA_BARRA);
  if (cheio > 0) tela.fillRoundRect(xBarra, yBarra, cheio, 4, 2, aTocar ? VERDE : TFT_WHITE);
  tela.fillCircle(xBarra + cheio, yBarra + 2, 5, TFT_WHITE);

  // --- tempos ---
  tela.setFont(&fonts::Font2);
  tela.setTextColor(CINZA_TXT);
  tela.setTextDatum(top_left);
  tela.drawString(formatarTempo(prog), xBarra, 102);
  tela.setTextDatum(top_right);
  tela.drawString(formatarTempo(duracaoMs), xBarra + largBarra, 102);
  tela.setTextDatum(top_left);

  // --- linha de aviso: aviso temporario tem prioridade sobre o estado ---
  String linha = (millis() < avisoAte) ? aviso : estado;
  if (linha.length() > 0) {
    tela.setFont(&fonts::Font0);
    tela.setTextColor(TFT_YELLOW);
    tela.setTextDatum(top_center);
    tela.drawString(caber(linha, 230), 120, 124);
    tela.setTextDatum(top_left);
  }
}

void desenhar() {
  BLOQUEAR();
  tela.fillSprite(FUNDO);
  if (musica.length() == 0) ecraEspera();
  else ecraMusica();
  tela.pushSprite(0, 0);
  LIBERTAR();
}

void definirEstado(const String& e) {
  BLOQUEAR();
  estado = e;
  LIBERTAR();
}

void mostrarAviso(const String& texto, unsigned long duracao = 4000) {
  BLOQUEAR();
  aviso = texto;
  avisoAte = millis() + duracao;
  LIBERTAR();
  Serial.println("AVISO: " + texto);
}

// Avanca o marquee: pausa 2 s no inicio, depois desliza 1 px a cada 30 ms
void avancarMarquee() {
  tela.setFont(&fonts::FreeSansBold12pt7b);
  int larg = tela.textWidth(musica);
  if (larg <= 150) { deslocamento = 0; return; }
  if (deslocamento == 0 && millis() - inicioPausaMarquee < 2000) return;
  if (millis() - ultimoPasso < 30) return;
  ultimoPasso = millis();
  deslocamento++;
  if (deslocamento >= larg + ESPACO_MARQUEE) {
    deslocamento = 0;
    inicioPausaMarquee = millis();
  }
}

// =====================================================================
// Tokens
// =====================================================================
bool renovarToken() {
  WiFiClientSecure cliente;
  prepararCliente(cliente);
  HTTPClient http;
  http.begin(cliente, "https://accounts.spotify.com/api/token");
  http.addHeader("Content-Type", "application/x-www-form-urlencoded");
  String corpo = "grant_type=refresh_token&refresh_token=" + refreshToken +
                 "&client_id=" + String(SPOTIFY_CLIENT_ID);
  int codigo = http.POST(corpo);
  String resposta = http.getString();
  if (codigo < 0) {
    char erroTls[100] = "";
    cliente.lastError(erroTls, sizeof(erroTls));
    Serial.printf("Token: ligacao falhou: %s | TLS: %s\n", http.errorToString(codigo).c_str(), erroTls);
  }
  http.end();

  if (codigo != 200) {
    Serial.printf("Erro ao renovar token (%d): %s\n", codigo, resposta.c_str());
    if (codigo < 0) definirEstado("Ligacao segura falhou (ver Serial)");
    else definirEstado("Erro token " + String(codigo) + " - refaz o get_token.py");
    return false;
  }
  JsonDocument doc;
  if (deserializeJson(doc, resposta)) { definirEstado("Resposta do token invalida"); return false; }

  accessToken = doc["access_token"].as<String>();
  long expiraEmSeg = doc["expires_in"] | 3600;
  tokenExpiraEm = millis() + (expiraEmSeg - 60) * 1000UL;

  if (doc["refresh_token"].is<const char*>()) {
    String novo = doc["refresh_token"].as<String>();
    if (novo.length() > 0 && novo != refreshToken) {
      refreshToken = novo;
      prefs.putString("refresh", refreshToken);
      Serial.println("Refresh token novo guardado na NVS.");
    }
  }
  Serial.println("Access token renovado.");
  return true;
}

bool garantirToken() {
  if (accessToken.length() == 0 || millis() > tokenExpiraEm) return renovarToken();
  return true;
}

// =====================================================================
// API
// =====================================================================
int pedidoApi(const char* metodo, const String& caminho, String& resposta) {
  if (!garantirToken()) return -1;
  WiFiClientSecure cliente;
  prepararCliente(cliente);
  HTTPClient http;
  http.begin(cliente, "https://api.spotify.com/v1" + caminho);
  http.addHeader("Authorization", "Bearer " + accessToken);
  int codigo;
  if (strcmp(metodo, "GET") == 0) {
    codigo = http.GET();
  } else {
    http.addHeader("Content-Length", "0");
    codigo = http.sendRequest(metodo, "");
  }
  resposta = (codigo > 0) ? http.getString() : "";
  if (codigo < 0) {
    char erroTls[100] = "";
    cliente.lastError(erroTls, sizeof(erroTls));
    Serial.printf("Ligacao falhou: %s | TLS: %s\n", http.errorToString(codigo).c_str(), erroTls);
  }
  http.end();
  if (codigo == 401) accessToken = "";
  return codigo;
}

// Descarrega a capa (JPEG pequeno) e desenha-a no sprite 'capa'
bool baixarCapa(const String& url, int larguraImagem) {
  WiFiClientSecure cliente;
  prepararCliente(cliente);
  HTTPClient http;
  http.begin(cliente, url);
  int codigo = http.GET();
  if (codigo != 200) { http.end(); return false; }

  int tamanho = http.getSize();
  if (tamanho <= 0 || tamanho > 200000) { http.end(); return false; }

  uint8_t* buf = (uint8_t*)ps_malloc(tamanho);
  if (!buf) buf = (uint8_t*)malloc(tamanho);
  if (!buf) { http.end(); return false; }

  WiFiClient* stream = http.getStreamPtr();
  int lidos = 0;
  unsigned long inicio = millis();
  while (lidos < tamanho && millis() - inicio < 6000) {
    size_t disp = stream->available();
    if (disp) {
      size_t quero = (size_t)(tamanho - lidos);
      if (disp < quero) quero = disp;
      lidos += stream->readBytes(buf + lidos, quero);
    } else if (!http.connected()) {
      break;
    } else {
      delay(2);
    }
  }
  http.end();

  bool ok = false;
  if (lidos == tamanho) {
    float escala = (float)TAM_CAPA / (float)(larguraImagem > 0 ? larguraImagem : TAM_CAPA);
    BLOQUEAR();   // o nucleo do ecra nao pode usar a capa enquanto a desenhamos
    capa.fillSprite(CINZA_BARRA);
    ok = capa.drawJpg(buf, tamanho, 0, 0, TAM_CAPA, TAM_CAPA, 0, 0, escala, escala);
    temCapa = ok;
    LIBERTAR();
  }
  free(buf);
  Serial.printf("Capa: %s (%d bytes)\n", ok ? "ok" : "falhou", tamanho);
  return ok;
}

void atualizarMusica() {
  String resposta;
  int codigo = pedidoApi("GET", "/me/player/currently-playing", resposta);

  if (codigo == 204) {
    BLOQUEAR(); musica = ""; idMusica = ""; estado = "Nada a tocar no Spotify"; LIBERTAR();
    return;
  }
  if (codigo != 200) {
    if (codigo > 0) Serial.printf("currently-playing -> %d: %s\n", codigo, resposta.c_str());
    if (codigo != 401) definirEstado("Erro API " + String(codigo));
    return;
  }

  JsonDocument filtro;
  filtro["is_playing"] = true;
  filtro["progress_ms"] = true;
  filtro["item"]["id"] = true;
  filtro["item"]["name"] = true;
  filtro["item"]["duration_ms"] = true;
  filtro["item"]["artists"][0]["name"] = true;
  filtro["item"]["album"]["images"][0]["url"] = true;
  filtro["item"]["album"]["images"][0]["width"] = true;

  JsonDocument doc;
  if (deserializeJson(doc, resposta, DeserializationOption::Filter(filtro))) {
    definirEstado("JSON invalido");
    return;
  }
  if (doc["item"].isNull()) {
    BLOQUEAR(); musica = ""; idMusica = ""; estado = "A tocar algo sem detalhes"; LIBERTAR();
    return;
  }

  // 1) Ler tudo para variaveis locais (sem trinco: pode demorar)
  String novoId = doc["item"]["id"].as<String>();
  String novaMusica = semAcentos(doc["item"]["name"].as<String>());
  String a = "";
  for (JsonVariant x : doc["item"]["artists"].as<JsonArray>()) {
    if (a.length() > 0) a += ", ";
    a += x["name"].as<String>();
  }
  String novoArtista = semAcentos(a);
  bool novoATocar = doc["is_playing"] | false;
  long novoProgresso = doc["progress_ms"] | 0;
  long novaDuracao = doc["item"]["duration_ms"] | 1;
  if (novaDuracao <= 0) novaDuracao = 1;

  String url = "";
  int larg = 0;
  for (JsonVariant img : doc["item"]["album"]["images"].as<JsonArray>()) {
    int w = img["width"] | 0;
    if (url.length() == 0 || (w > 0 && w < larg)) {
      url = img["url"].as<String>();
      larg = w;
    }
  }

  // 2) Copiar para o estado partilhado (com trinco, muito rapido)
  bool mudouMusica;
  BLOQUEAR();
  mudouMusica = (novoId != idMusica);
  musica = novaMusica;
  artista = novoArtista;
  aTocar = novoATocar;
  progressoMs = novoProgresso;
  momentoProgresso = millis();
  duracaoMs = novaDuracao;
  estado = "";
  if (mudouMusica) {
    idMusica = novoId;
    deslocamento = 0;
    inicioPausaMarquee = millis();
    temCapa = false;
  }
  LIBERTAR();

  // 3) Musica nova -> descarregar a capa (sem trinco; so a descodificacao o usa)
  if (mudouMusica && url.length() > 0) baixarCapa(url, larg);
}

void tratarErroControlo(int codigo) {
  if (codigo == 403) mostrarAviso("Spotify recusou o comando (403)");
  else if (codigo == 404) mostrarAviso("Abre o Spotify num dispositivo");
  else if (codigo >= 300 || codigo < 0) mostrarAviso("Erro controlo " + String(codigo));
}

void executarComando(int cmd) {
  String resposta;
  int codigo;
  if (cmd == PAUSAR)        codigo = pedidoApi("PUT", "/me/player/pause", resposta);
  else if (cmd == TOCAR)    codigo = pedidoApi("PUT", "/me/player/play", resposta);
  else if (cmd == ANTERIOR) codigo = pedidoApi("POST", "/me/player/previous", resposta);
  else                      codigo = pedidoApi("POST", "/me/player/next", resposta);
  if (!(codigo >= 200 && codigo < 300)) tratarErroControlo(codigo);
}

// Menos pedidos quando ninguem esta a ver/ouvir = menos Wi-Fi = mais bateria
unsigned long intervaloAtual() {
  if (modoEcra == ECRA_APAGADO) return 15000;
  BLOQUEAR();
  bool tocando = aTocar;
  LIBERTAR();
  return tocando ? INTERVALO_PEDIDO : 10000;
}

// ---------------------------------------------------------------------
// Tarefa de rede (corre no nucleo 0)
// ---------------------------------------------------------------------
void tarefaRede(void*) {
  unsigned long ultimoPedido = 0;
  for (;;) {
    if (WiFi.status() != WL_CONNECTED) {
      definirEstado("Wi-Fi em baixo, a religar...");
      WiFi.reconnect();
      vTaskDelay(pdMS_TO_TICKS(3000));
      continue;
    }

    int cmd = comandoPendente;
    if (cmd != NENHUM) {
      comandoPendente = NENHUM;
      executarComando(cmd);
      vTaskDelay(pdMS_TO_TICKS((cmd == PROXIMA || cmd == ANTERIOR) ? 600 : 400));  // tempo para o Spotify aplicar
      atualizarMusica();
      ultimoPedido = millis();
    } else if (millis() - ultimoPedido > intervaloAtual()) {
      atualizarMusica();
      ultimoPedido = millis();
    }
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}

// =====================================================================
// Wi-Fi
// =====================================================================
void ligarWifi() {
  estado = "A ligar ao Wi-Fi...";
  musica = "";
  desenhar();
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  unsigned long inicio = millis();
  while (WiFi.status() != WL_CONNECTED) {
    delay(250);
    if (millis() - inicio > 20000) {
      estado = "Wi-Fi falhou: rede 2,4 GHz? password?";
      desenhar();
      WiFi.disconnect();
      delay(2000);
      WiFi.begin(WIFI_SSID, WIFI_PASS);
      inicio = millis();
    }
  }
  Serial.print("Wi-Fi ligado. IP: ");
  Serial.println(WiFi.localIP());
  estado = "Wi-Fi ligado";
  desenhar();
}

// =====================================================================
// Arranque e ciclo
// =====================================================================
void setup() {
  auto cfg = M5.config();
  M5.begin(cfg);
  M5.Display.setRotation(1);
  M5.Display.setBrightness(BRILHO_NORMAL);
  Serial.begin(115200);

  trinco = xSemaphoreCreateRecursiveMutex();

  VERDE       = M5.Display.color565(30, 215, 96);    // verde Spotify
  CINZA_TXT   = M5.Display.color565(179, 179, 179);
  CINZA_BARRA = M5.Display.color565(64, 64, 64);
  FUNDO       = M5.Display.color565(18, 18, 18);     // preto Spotify
  LARANJA     = M5.Display.color565(255, 165, 0);

  tela.setColorDepth(16);
  tela.createSprite(M5.Display.width(), M5.Display.height());
  capa.setColorDepth(16);
  capa.createSprite(TAM_CAPA, TAM_CAPA);

  prefs.begin("spotify", false);
  if (prefs.getString("inicial", "") != SPOTIFY_REFRESH_TOKEN) {
    prefs.putString("inicial", SPOTIFY_REFRESH_TOKEN);
    prefs.putString("refresh", SPOTIFY_REFRESH_TOKEN);
  }
  refreshToken = prefs.getString("refresh", SPOTIFY_REFRESH_TOKEN);

  ligarWifi();

  // Acertar o relogio (precisa de Wi-Fi). Espera ate 10 s.
  definirEstado("A acertar o relogio...");
  desenhar();
  configTime(0, 0, "pool.ntp.org", "time.google.com");
  unsigned long t0 = millis();
  while (time(nullptr) < 1700000000 && millis() - t0 < 10000) delay(200);
  Serial.printf("Relogio: %ld\n", (long)time(nullptr));

  definirEstado("A falar com o Spotify...");
  desenhar();

  // Arranca a tarefa de rede no nucleo 0 (24 KB de pilha: o HTTPS precisa de folga)
  ultimaAtividade = millis();
  xTaskCreatePinnedToCore(tarefaRede, "rede", 24576, nullptr, 1, nullptr, 0);
}

unsigned long ultimoDesenho = 0;

void mudarModoEcra(int novo) {
  if (novo == modoEcra) return;
  if (novo == ECRA_APAGADO) {
    M5.Display.setBrightness(0);
    M5.Display.sleep();                 // desliga o controlador do ecra
  } else {
    if (modoEcra == ECRA_APAGADO) M5.Display.wakeup();
    M5.Display.setBrightness(novo == ECRA_NORMAL ? BRILHO_NORMAL : BRILHO_BAIXO);
  }
  modoEcra = novo;
  Serial.printf("Modo do ecra: %d\n", novo);
}

void loop() {
  M5.update();

  // Com o ecra escuro/apagado, o 1.o toque so acorda (e ignora os cliques desse toque)
  if ((M5.BtnA.wasPressed() || M5.BtnB.wasPressed()) && modoEcra != ECRA_NORMAL) {
    ultimaAtividade = millis();
    mudarModoEcra(ECRA_NORMAL);
    ignorarCliquesAte = millis() + 700;
  }
  bool ignorar = millis() < ignorarCliquesAte;

  // --- Botao azul ---
  if (!ignorar && M5.BtnA.wasSingleClicked()) {          // 1 clique: play/pausa
    Serial.println("BtnA: 1 clique");
    ultimaAtividade = millis();
    BLOQUEAR();
    if (musica.length() > 0) {
      progressoMs = progressoAgora();
      momentoProgresso = millis();
      comandoPendente = aTocar ? PAUSAR : TOCAR;
      aTocar = !aTocar;
    } else {
      comandoPendente = TOCAR;
    }
    LIBERTAR();
  }
  if (!ignorar && M5.BtnA.wasDoubleClicked()) {          // 2 cliques: anterior
    Serial.println("BtnA: 2 cliques");
    ultimaAtividade = millis();
    definirEstado("A voltar a anterior...");
    comandoPendente = ANTERIOR;
  }
  // --- Botao lateral: proxima ---
  if (!ignorar && M5.BtnB.wasClicked()) {
    Serial.println("BtnB: proxima");
    ultimaAtividade = millis();
    definirEstado("A passar a proxima...");
    comandoPendente = PROXIMA;
  }

  // Musica a tocar conta como atividade (acorda o ecra sozinho)
  BLOQUEAR();
  bool tocando = aTocar && musica.length() > 0;
  LIBERTAR();
  if (tocando) ultimaAtividade = millis();

  unsigned long parado = millis() - ultimaAtividade;
  if (parado > TEMPO_APAGAR) mudarModoEcra(ECRA_APAGADO);
  else if (parado > TEMPO_ESCURECER) mudarModoEcra(ECRA_ESCURO);
  else mudarModoEcra(ECRA_NORMAL);

  // Desenhar: 30x/s normal, 5x/s escuro, nada se apagado
  unsigned long periodo = (modoEcra == ECRA_NORMAL) ? 33 : 200;
  if (modoEcra != ECRA_APAGADO && millis() - ultimoDesenho > periodo) {
    ultimoDesenho = millis();
    BLOQUEAR();
    if (musica.length() > 0) avancarMarquee();
    LIBERTAR();
    desenhar();
  }

  delay(modoEcra == ECRA_APAGADO ? 50 : 5);
}
