# API de rede do freeaoe — protocolo UDP

[English](net-api.md) | **Português**

Este documento descreve o protocolo que o servidor do freeaoe fala na rede.
Ele basta para escrever um cliente (bot, IA, ferramenta) em **qualquer
linguagem que mande datagramas UDP**. Estão aqui:
- como montar cada pacote, byte a byte;
- o valor de cada campo;
- a ordem das mensagens;
- as regras de reenvio.

A fonte da verdade é [src/net/NetProtocol.h](../src/net/NetProtocol.h).
Python e C# têm bibliotecas prontas, citadas no [apêndice](#apêndice-bibliotecas-prontas).

Índice:
1. [Modelo](#1-modelo)
2. [Subindo o servidor](#2-subindo-o-servidor)
3. [Transporte e tipos de dados](#3-transporte-e-tipos-de-dados)
4. [Cabeçalho](#4-cabeçalho)
5. [Tipos de mensagem](#5-tipos-de-mensagem)
6. [Canal confiável](#6-canal-confiável)
7. [Ciclo da conexão](#7-ciclo-da-conexão)
8. [Mensagens do cliente](#8-mensagens-do-cliente-para-o-servidor)
9. [Mensagens do servidor](#9-mensagens-do-servidor-para-o-cliente)
10. [Snapshot](#10-snapshot)
11. [Comandos](#11-comandos)
12. [Tabelas de valores](#12-tabelas-de-valores)
13. [Observadores](#13-observadores)
14. [Log da partida](#14-log-da-partida)
15. [Cliente mínimo](#15-cliente-mínimo-só-socket-udp)

---

## 1. Modelo

- **Servidor autoritativo.** Só o servidor simula o jogo. O cliente manda
  **comandos** ("mova as unidades 10 e 14 para (60, 30)") e recebe
  **snapshots**, isto é, fotos periódicas do que o jogador pode ver.
- **Partidas NxN, com N de 1 a 4.** São dois times de N jogadores, e os ids
  de jogador são fixos por time:

  | Id | Quem |
  |---|---|
  | `0` | Gaia: natureza, animais e recursos. |
  | `1 .. N` | Time 1. |
  | `N+1 .. 2N` | Time 2. |

- **Mapa.** Por padrão é dividido ao meio: o time 1 começa numa metade e o
  time 2 na outra.
- **Cada jogador comanda só as próprias unidades.** Isso vale também para as
  dos aliados.
- **A posse é verificada quando o comando é executado.** Uma unidade
  convertida por um monk passa para o dono do monk, e o dono antigo recebe
  `not_owner` no próximo comando para ela.
- **A visão é compartilhada pelo time.** O servidor nunca envia o que está
  sob o fog:
  - unidades inimigas e de Gaia só vão em tiles visíveis para o time;
  - o terreno só vai para tiles explorados;
  - recursos, fila de produção e alvo só vão das unidades próprias.
- **Não existe "selecionar" no protocolo.** Selecionar uma unidade é escolher
  o id dela no snapshot. Todo comando leva a lista de ids que deve executá-lo.
- **Tela e API usam o mesmo protocolo.** A tela do freeaoe (`--connect`) é só
  mais um cliente.

---

## 2. Subindo o servidor

O caminho dos dados do jogo fica guardado na configuração. Se ainda não
estiver, passe `--game-path=/caminho/aoc` uma vez.

```sh
./build/freeaoe --server --team-size=1 --game-sample=arabia --port=27015
```

| Opção | Padrão | O que faz |
|---|---|---|
| `--server` | | Hospeda a partida. A janela vira espectador. |
| `--port=N` | `27015` | Porta UDP. |
| `--team-size=N` | `1` | Jogadores por time, de 1 a 4. A partida começa quando os 2N lugares estão ocupados. |
| `--game-sample=arabia\|arena\|duel` | | Mapa gerado. `duel` é um mapa pequeno com monks. |
| `--map-seed=N` | aleatória | Semente do mapa. |
| `--allow-observers` | desligado | Aceita observadores (seção 13). |
| `--log-dir=DIR` | `logs` | Pasta do log (seção 14). |
| `--net-loss=P` | `0` | Só para testes: descarta P% dos pacotes recebidos. |

Na janela de espectador:
- **F1 a F8:** a visão de cada jogador;
- **F9 e F10:** a visão do time 1 e do time 2;
- **F11:** tudo, sem fog.

Um cliente com tela entra com
`./build/freeaoe --connect=127.0.0.1:27015 --player-name=Ana --team=1`.

---

## 3. Transporte e tipos de dados

- **UDP.** Cada mensagem vai num datagrama. O datagrama tem **cabeçalho de 24
  bytes + payload** e no máximo **1200 bytes** no total.
- **Little endian** em todos os números.
- **Sem alinhamento nem padding.** Os campos vêm colados, na ordem das
  tabelas.
- **Posições em tiles**, como `f32`. O tile `(x, y)` vai de `x` a `x+1`, e o
  centro dele é `(x + 0.5, y + 0.5)`.
- **Ângulos em radianos.**

| Tipo | Bytes | Descrição |
|---|---|---|
| `u8` | 1 | Inteiro sem sinal. |
| `i8` | 1 | Inteiro com sinal. |
| `u16` | 2 | Inteiro sem sinal, little endian. |
| `u32` | 4 | Inteiro sem sinal, little endian. |
| `f32` | 4 | Float IEEE 754 de precisão simples, little endian. |
| `str` | 2 + n | `u16` com o número de **bytes** e depois os bytes em UTF-8, sem `\0`. |
| `lista<T>` | 1, 2 ou 4 + n×T | Contador (o tipo do contador está em cada tabela) e os n elementos. |

Exemplos:
- `f32` 59.0 = `00 00 6c 42`;
- `u32` 10 = `0a 00 00 00`;
- `str` "Ana" = `03 00 41 6e 61`.

---

## 4. Cabeçalho

Todo datagrama, nos dois sentidos, começa com estes 24 bytes:

| Offset | Tipo | Campo | Valor |
|---|---|---|---|
| 0 | u32 | `magic` | `0x454F4146`. Nos bytes: `46 41 4f 45` ("FAOE"). |
| 4 | u8 | `version` | `2` |
| 5 | u8 | `type` | Tipo da mensagem (seção 5). |
| 6 | u16 | `reserved` | `0` |
| 8 | u32 | `token` | Token da sessão, recebido no WELCOME. `0` antes disso. |
| 12 | u32 | `seq` | Número de sequência, só nas mensagens confiáveis. `0` nas não confiáveis. |
| 16 | u32 | `ack` | Maior `seq` tal que **todas** as mensagens confiáveis até ela chegaram. `0` se nenhuma. |
| 20 | u32 | `ackBits` | Bit `i` ligado: a mensagem `ack + 2 + i` também chegou (fora de ordem). Pode ir sempre `0`. |

O payload, se houver, começa no byte 24.

O servidor **descarta em silêncio**:
- datagramas com `magic` ou `version` errados;
- datagramas com `token` desconhecido;
- datagramas com `token` que veio de outro endereço ou porta. A exceção é o
  HELLO, que serve para reconectar.

---

## 5. Tipos de mensagem

| `type` | Nome | Sentido | Canal | Payload |
|---|---|---|---|---|
| 1 | HELLO | C → S | não confiável | [8.1](#81-hello-type--1) |
| 2 | COMMAND | C → S | **confiável** | [8.2](#82-command-type--2-confiável) |
| 3 | PING | C → S | não confiável | [8.3](#83-ping-type--3) |
| 4 | BYE | C → S | não confiável | vazio |
| 5 | ACK | C ↔ S | não confiável | vazio (só o cabeçalho) |
| 10 | WELCOME | S → C | não confiável | [9.1](#91-welcome-type--10) |
| 11 | REJECT | S → C | não confiável | [9.2](#92-reject-type--11) |
| 12 | LOBBY | S → C | **confiável** | [9.3](#93-lobby-type--12-confiável) |
| 13 | START | S → C | **confiável** | [9.4](#94-start-type--13-confiável) |
| 14 | SNAPSHOT_FRAGMENT | S → C | não confiável | [10](#10-snapshot) |
| 15 | TERRAIN | S → C | **confiável** | [9.5](#95-terrain-type--15-confiável) |
| 16 | CMD_RESULT | S → C | **confiável** | [9.6](#96-cmd_result-type--16-confiável) |
| 17 | EVENT | S → C | **confiável** | [9.7](#97-event-type--17-confiável) |
| 18 | GAME_OVER | S → C | **confiável** | [9.8](#98-game_over-type--18-confiável) |
| 19 | PONG | S → C | não confiável | [9.9](#99-pong-type--19) |

---

## 6. Canal confiável

As mensagens marcadas como **confiáveis** chegam exatamente uma vez e em
ordem. O protocolo garante isso com números de sequência e confirmações.
Cada sentido tem a **própria** numeração: o `seq` do cliente não tem relação
com o do servidor.

### Ao enviar uma mensagem confiável

1. Dê a ela o próximo `seq`. A primeira mensagem confiável da sessão é `1`,
   depois `2`, `3` e assim por diante.
2. Monte o datagrama com esse `seq` no cabeçalho e envie.
3. Guarde o datagrama numa lista de pendentes.
4. Enquanto ele estiver pendente, **reenvie o mesmo datagrama a cada 200 ms**,
   com o mesmo `seq`. Os campos `ack` e `ackBits` podem ser atualizados.
5. A mensagem está confirmada quando chega do outro lado **qualquer**
   datagrama com `ack >= seq`, ou com o bit `seq - ack - 2` ligado em
   `ackBits`. Aí ela sai da lista de pendentes.

### Ao receber um datagrama

1. Leia `ack` e `ackBits` e tire das pendentes as suas mensagens confirmadas.
   Faça isso em **todo** datagrama, inclusive nos não confiáveis.
2. Se `seq = 0`, a mensagem é não confiável: processe e pronto.
3. Se `seq ≠ 0`, ela é confiável. Seja `recebido` o maior seq que você já
   recebeu em ordem:

   | Caso | O que fazer |
   |---|---|
   | `seq <= recebido` | Duplicata: descarte, mas confirme de novo. |
   | `seq == recebido + 1` | Processe. `recebido = seq`. Processe também as que estavam guardadas na sequência. |
   | `seq > recebido + 1` | Chegou fora de ordem. Guarde para depois, ou descarte: o servidor reenvia em 200 ms. |

4. Confirme. Todo datagrama que você envia leva `ack = recebido`. Se não tiver
   nada para enviar, mande um **ACK** (type 5, só o cabeçalho) logo depois de
   receber mensagens confiáveis.

`ackBits` é opcional para um cliente simples. Mandar sempre `0` funciona, só
causa alguns reenvios a mais quando há perda.

Exemplo: o cliente recebeu as mensagens 1 a 7 do servidor, não recebeu a 8 e
recebeu a 9 e a 11. O ACK fica `ack = 7` e `ackBits = 0b101`, porque o bit 0
corresponde à mensagem 9 e o bit 2 à 11:

```
46 41 4f 45  01  05  00 00  4d 3c 2b 1a  00 00 00 00  07 00 00 00  05 00 00 00
magic        ver ACK res.   token        seq=0        ack=7        ackBits=5
```

---

## 7. Ciclo da conexão

```
cliente                                         servidor
  HELLO {nome, tipo, time}               ──▶
                                          ◀──   WELCOME {playerId, time, token, mapa}  ou REJECT
                                          ◀──   LOBBY   (de novo a cada entrada/saída)
                                          ◀──   START   (quando os 2N lugares estão ocupados)
                                          ◀──   TERRAIN (tiles recém-explorados pelo time)
                                          ◀──   SNAPSHOT_FRAGMENT ... (a cada 100 ms)
  COMMAND {commandId, ...}               ──▶
                                          ◀──   CMD_RESULT {commandId, código, detalhe}
                                          ◀──   EVENT (conversão, derrota, conexão)
  PING {t}                               ──▶
                                          ◀──   PONG {t}
                                          ◀──   GAME_OVER {time vencedor}
  BYE                                    ──▶
```

| Regra | Valor |
|---|---|
| Repetir o HELLO até chegar WELCOME ou REJECT | a cada 0,5 s |
| Depois do WELCOME, todo datagrama leva o `token` no cabeçalho | |
| Mandar algum datagrama (PING serve) pelo menos a cada | 1 s |
| O servidor considera o jogador desconectado depois de | 10 s sem receber nada |
| As unidades de um desconectado continuam no jogo; sem voltar, ele é dado como desistente depois de | 120 s |
| Intervalo dos snapshots | 100 ms |
| COMMAND antes do START | volta `not_running` |
| Ordem entre canais | Snapshots não passam pela fila confiável, então o primeiro pode chegar **antes** do START. Só a ordem dentro do canal confiável é garantida. |
| HELLO sem token depois do START | `REJECT game_started` |
| BYE | Sai da partida, o que conta como desistência. |

### Reconexão

Mande um HELLO com o **token antigo** no campo `token` do cabeçalho. Pode ser
de outro endereço ou porta. O servidor então:
1. devolve o mesmo lugar;
2. **zera o canal confiável dos dois lados**: os dois voltam a contar `seq`
   a partir de 1;
3. reenvia WELCOME (com `running = 1`), START, se a partida já começou, e
   todo o terreno explorado.

Outros HELLO com o token, antes de o cliente mandar qualquer outra coisa, só
recebem o WELCOME de novo: o servidor não recomeça duas vezes para a mesma
reconexão, então um WELCOME atrasado não deixa os dois lados contando
diferente.

Do lado do cliente, se o servidor ficar 3 s em silêncio:
1. mande um HELLO com o token a cada 1 s até chegar um WELCOME. Snapshots
   podem voltar antes dele: eles não contam;
2. enquanto isso, **não mande mais nada** (nem PING, ACK ou COMMAND) e ignore
   as outras mensagens: elas são de um canal que um dos lados já descartou;
3. quando o WELCOME chegar, zere o canal e siga. Um WELCOME que responde a um
   HELLO **sem** token (enviado duas vezes ao entrar) não zera nada.

---

## 8. Mensagens do cliente para o servidor

Os offsets são contados a partir do início do **payload**, ou seja, do byte
24 do datagrama.

### 8.1 HELLO (type = 1)

| Offset | Tipo | Campo | Valores |
|---|---|---|---|
| 0 | str | `name` | Nome do jogador. |
| 2+n | u8 | `kind` | `0` tela, `1` API (bot), `2` observador. |
| 3+n | u8 | `team` | `0` tanto faz (o servidor escolhe o time com menos gente), `1` ou `2`. |
| 4+n | u8 | `watch` | **Só quando `kind = 2`:** id do jogador a observar. Nos outros casos, não envie o byte. |

Exemplo: "Ana", bot, time 2 (31 bytes):

```
46 41 4f 45 01 01 00 00  00 00 00 00  00 00 00 00  00 00 00 00  00 00 00 00   cabeçalho: type=1, token=0, seq=0
03 00 41 6e 61                                                                name = "Ana"
01                                                                            kind = 1 (API)
02                                                                            team = 2
```

### 8.2 COMMAND (type = 2, confiável)

Todos os comandos usam o mesmo layout. Os campos que um comando não usa vão
como `0`. Os campos de cada comando estão na [seção 11](#11-comandos).

| Offset | Tipo | Campo | Descrição |
|---|---|---|---|
| 0 | u32 | `commandId` | Escolhido pelo cliente e devolvido no CMD_RESULT. Use um contador. |
| 4 | u8 | `type` | Tipo do comando (seção 11). |
| 5 | u8 | `param` | STANCE: a postura. FORMATION: a formação. BUILD: a orientação (normalmente 0). |
| 6 | u16 | `typeId` | BUILD/TRAIN: id do tipo de unidade. RESEARCH: id da pesquisa. |
| 8 | u16 | `count` | TRAIN: quantas unidades (de 1 a 20). |
| 10 | u32 | `target` | ACT_ON/GARRISON: unidade alvo. TRAIN/RESEARCH/UNGARRISON: o prédio. |
| 14 | f32 | `x` | MOVE/BUILD: posição em tiles. |
| 18 | f32 | `y` | |
| 22 | u16 | `unitCount` | Quantas unidades vêm a seguir (até 200). |
| 24 | u32 × n | `units` | Ids das unidades que executam o comando. |

Tamanho: 24 + 4×n bytes de payload.

Exemplo: BUILD de uma casa (tipo 70) em (59, 29), com o aldeão 10. É o
primeiro comando (`commandId = 1`, `seq = 1`) e o cliente já recebeu 3
mensagens do servidor (`ack = 3`). Token `0x1A2B3C4D`, 52 bytes no total:

```
46 41 4f 45 01 02 00 00  4d 3c 2b 1a  01 00 00 00  03 00 00 00  00 00 00 00   cabeçalho: type=2, token, seq=1, ack=3
01 00 00 00                commandId = 1
03                         type = 3 (BUILD)
00                         param = 0 (orientação)
46 00                      typeId = 70 (casa)
00 00                      count = 0
00 00 00 00                target = 0
00 00 6c 42                x = 59.0
00 00 e8 41                y = 29.0
01 00                      unitCount = 1
0a 00 00 00                units[0] = 10
```

### 8.3 PING (type = 3)

| Offset | Tipo | Campo |
|---|---|---|
| 0 | u32 | `time`: qualquer valor, normalmente o relógio do cliente em ms. Volta igual no PONG, o que dá o RTT. |

### 8.4 BYE (type = 4) e ACK (type = 5)

Os dois têm payload vazio.

---

## 9. Mensagens do servidor para o cliente

### 9.1 WELCOME (type = 10)

É a resposta a um HELLO aceito. Como chega a cada HELLO, um WELCOME repetido
é normal.

| Offset | Tipo | Campo | Descrição |
|---|---|---|---|
| 0 | u8 | `playerId` | Seu id de jogador. Para um observador, o id do jogador observado. |
| 1 | u8 | `team` | `1` ou `2`. |
| 2 | u8 | `color` | Índice da cor. |
| 3 | u8 | `teamSize` | N. |
| 4 | u32 | `token` | Ponha este valor no cabeçalho de tudo que mandar daqui em diante. |
| 8 | u16 | `mapCols` | Largura do mapa em tiles. |
| 10 | u16 | `mapRows` | Altura do mapa em tiles. |
| 12 | u8 | `running` | `1` se a partida já está em andamento (reconexão). |

Exemplo de payload: jogador 2, time 2, cor 2, 1x1, token `0x1A2B3C4D`, mapa
168×168:

```
02 02 02 01  4d 3c 2b 1a  a8 00  a8 00  00
```

### 9.2 REJECT (type = 11)

| Offset | Tipo | Campo |
|---|---|---|
| 0 | u8 | `reason`: ver a [tabela 12.1](#121-motivos-de-reject). |
| 1 | str | `message`: texto legível. |

### 9.3 LOBBY (type = 12, confiável)

| Tipo | Campo |
|---|---|
| u8 | `teamSize` |
| u8 | `n`: jogadores no lobby. |
| n × | `u8 playerId`, `u8 team`, `u8 connected` (0/1), `u8 kind`, `str name` |

### 9.4 START (type = 13, confiável)

A partida começou. Os snapshots vêm a seguir.

| Tipo | Campo |
|---|---|
| u16 | `mapCols` |
| u16 | `mapRows` |
| u8 | `n` |
| n × | `u8 playerId`, `u8 team`, `u8 color`, `u16 civId`, `str name` |

### 9.5 TERRAIN (type = 15, confiável)

Traz o terreno dos tiles que **o seu time acabou de explorar**. Cada mensagem
tem até 195 tiles; um tile que nunca chegou é desconhecido.

| Tipo | Campo |
|---|---|
| u16 | `n` |
| n × | `u16 x`, `u16 y`, `u8 terrain` (id do terreno no `.dat`), `i8 elevation` |

### 9.6 CMD_RESULT (type = 16, confiável)

Há um CMD_RESULT para cada COMMAND recebido.

| Offset | Tipo | Campo | Descrição |
|---|---|---|---|
| 0 | u32 | `commandId` | O do COMMAND. |
| 4 | u8 | `code` | `0` = aceito. Os outros valores estão na [tabela 12.2](#122-códigos-de-resultado-cmd_result). |
| 5 | u32 | `createdId` | BUILD aceito: id da fundação criada. Nos outros casos, `0`. |
| 9 | str | `detail` | Motivo legível da recusa, ou vazio. |

Exemplos de payload:

```
01 00 00 00  00  0b 0a 00 00  00 00
commandId=1  ok  createdId=2571  detail=""

01 00 00 00  05  00 00 00 00  14 00 63 61 6e 27 74 20 70 6c 61 63 65 20 69 74 20 74 68 65 72 65
commandId=1  invalid_position    detail="can't place it there"
```

### 9.7 EVENT (type = 17, confiável)

| Offset | Tipo | Campo |
|---|---|---|
| 0 | u8 | `type`: ver a [tabela 12.3](#123-eventos-event). |
| 1 | u32 | `a` |
| 5 | u32 | `b` |
| 9 | u32 | `c` |
| 13 | u32 | `d` |
| 17 | str | `text`: descrição legível. |

### 9.8 GAME_OVER (type = 18, confiável)

| Offset | Tipo | Campo |
|---|---|---|
| 0 | u8 | `winningTeam`: `1` ou `2`; `0` quando ninguém vence. |

### 9.9 PONG (type = 19)

| Offset | Tipo | Campo |
|---|---|---|
| 0 | u32 | `time`: o mesmo valor do PING. |

---

## 10. Snapshot

A cada 100 ms o servidor monta um snapshot para cada jogador, com só o que o
time dele vê. O snapshot passa do tamanho de um datagrama, então vai em
**fragmentos**.

### 10.1 SNAPSHOT_FRAGMENT (type = 14)

| Offset | Tipo | Campo | Descrição |
|---|---|---|---|
| 0 | u32 | `id` | Número do snapshot, sempre crescente. |
| 4 | u16 | `index` | Posição deste pedaço, de `0` a `count-1`. |
| 6 | u16 | `count` | Total de pedaços. |
| 8 | bytes | `data` | O pedaço: o resto do datagrama, até 1168 bytes. |

Para montar:
1. Guarde os pedaços por `index`.
2. Quando tiver os `count` pedaços do mesmo `id`, concatene-os em ordem de
   `index`. O resultado é o snapshot (10.2).
3. Se chegar um `id` **maior** antes de completar o atual, descarte o atual
   e comece o novo.
4. Ignore pedaços com `id` menor ou igual ao último snapshot completo.

Snapshots não são reenviados. Se um se perder, o próximo chega em 100 ms.

### 10.2 Conteúdo do snapshot

| Tipo | Campo | Descrição |
|---|---|---|
| u32 | `number` | Igual ao `id` dos fragmentos. |
| u32 | `gameTime` | Milissegundos desde o início da partida. |
| u8 | `playerId` | |
| f32 | `food` | Seus recursos. Os dos aliados não são enviados. |
| f32 | `wood` | |
| f32 | `gold` | |
| f32 | `stone` | |
| f32 | `popUsed` | População atual. |
| f32 | `popCap` | Limite de população (casas). |
| u8 | `age` | Era: `0` Idade das Trevas, `1` Feudal, `2` Castelos, `3` Imperial. |
| u16 + n×u16 | `techs` | Ids das pesquisas concluídas. |
| u8 + n×4 | `players` | Para cada jogador da partida: `u8 playerId`, `u8 team`, `u8 alive`, `u8 connected`. |
| u16 | `visCols` | Igual a `mapCols`. |
| u16 | `visRows` | Igual a `mapRows`. |
| u32 + n×3 | `visibility` | Visibilidade do time em RLE (10.3). |
| u16 + n×unidade | `units` | As unidades (10.4). |

### 10.3 Visibilidade (RLE)

Começa com `u32 runCount`. Depois vêm `runCount` corridas, cada uma com
`u8 valor` e `u16 comprimento`.

Para decodificar, expanda as corridas em ordem: o resultado tem
`visCols × visRows` valores, linha por linha, e o tile `(x, y)` fica no
índice `y * visCols + x`.

| Valor | Significado |
|---|---|
| `0` | Inexplorado: o time nunca viu. |
| `1` | Explorado: já foi visto, mas agora está sob o fog. |
| `2` | Visível agora. |

Exemplo: `02 00 00 00  00 05 00  02 03 00` são duas corridas, cinco `0` e
três `2`, que expandem para `0 0 0 0 0 2 2 2`.

### 10.4 Unidade

Os 49 primeiros bytes vêm sempre. Os 14 seguintes só vêm nas unidades
**próprias**, isto é, quando o bit 0 de `flags` está ligado.

| Offset | Tipo | Campo | Descrição |
|---|---|---|---|
| 0 | u32 | `id` | Id único da unidade, nunca `0`. É o que vai nos comandos. |
| 4 | u16 | `typeId` | Tipo da unidade (tabela 12.10). |
| 6 | u8 | `owner` | Id do jogador dono; `0` = Gaia. |
| 7 | u8 | `flags` | Bits da tabela 12.6. |
| 8 | f32 | `x` | Posição em tiles. |
| 12 | f32 | `y` | |
| 16 | f32 | `z` | Altura. |
| 20 | f32 | `angle` | Em radianos. |
| 24 | f32 | `hp` | |
| 28 | f32 | `maxHp` | |
| 32 | f32 | `progress` | De 0 a 1: construção de um prédio ou criação da unidade. Um prédio está pronto quando chega a 1. |
| 36 | u8 | `actionType` | Tabela 12.7. |
| 37 | u8 | `unitState` | Tabela 12.8. |
| 38 | u16 | `taskType` | Tipo da tarefa no `.dat` (genie ActionType); `0` sem tarefa. |
| 40 | u8 | `carryType` | Recurso carregado (tabela 12.9). |
| 41 | f32 | `carryAmount` | Quanto está carregando. |
| 45 | u32 | `garrisonedIn` | Id do prédio onde está guarnecida, ou `0`. |
| | | | **Só para unidades próprias (`flags & 1`):** |
| 49 | u8 | `stance` | Tabela 12.5. |
| 50 | u8 | `formation` | Tabela 12.11. `0` (Linha) até um FORMATION mudar; só as unidades militares usam. |
| 51 | u8 | `queueLength` | Itens na fila de produção (prédios). |
| 52 | u16 | `producing` | Tipo de unidade ou pesquisa em produção; `0xFFFF` = nada. |
| 54 | u8 | `producingResearch` | `1` se `producing` é uma pesquisa. |
| 55 | f32 | `productionProgress` | De 0 a 1. |
| 59 | u32 | `targetId` | Alvo atual, ou `0`. |

Cada unidade ocupa 49 bytes, ou 63 se for própria.

### 10.5 Quais unidades vêm

| Unidade | Quando vem | Campos |
|---|---|---|
| Própria | Sempre. | Todos (63 bytes). |
| Aliada | Sempre. | Os 49 bytes visuais. |
| Inimiga ou de Gaia | Só se está num tile visível para o time. | Os 49 bytes visuais. |

Prédios e recursos que você viu e que agora estão no fog **não vêm** no
snapshot. Guarde-os do seu lado se quiser lembrar onde estão. Quando o tile
volta a ficar visível (valor 2) e a unidade não vem, ela deixou de existir.

---

## 11. Comandos

Cada comando é um COMMAND (8.2) com estes campos. Os campos que não
aparecem na coluna vão como `0`.

| `type` | Comando | Campos usados | O que faz |
|---|---|---|---|
| 1 | MOVE | `units`, `x`, `y` | Move as unidades até (x, y). Num prédio, define o ponto de encontro. |
| 2 | ACT_ON | `units`, `target` | "Clique direito" no alvo: o servidor escolhe a tarefa (ver abaixo). |
| 3 | BUILD | `units`, `typeId`, `x`, `y`, `param` | Coloca a fundação em (x, y), paga e manda os construtores. `createdId` = a fundação. |
| 4 | TRAIN | `target` = prédio, `typeId`, `count` | Põe `count` unidades na fila do prédio. |
| 5 | RESEARCH | `target` = prédio, `typeId` = pesquisa | Começa a pesquisa. |
| 6 | STOP | `units` | Cancela o que as unidades estão fazendo. |
| 7 | STANCE | `units`, `param` = postura | Muda a postura (tabela 12.5). |
| 8 | GARRISON | `units`, `target` = prédio | Guarnece num prédio do seu time. |
| 9 | UNGARRISON | `target` = prédio, `units` (vazio = todas) | Tira unidades do prédio. |
| 10 | DELETE | `units` | Mata as próprias unidades. |
| 11 | RESIGN | (nenhum) | Desiste da partida. |
| 12 | FORMATION | `units`, `param` = formação | Dá a formação a elas (tabela 12.11). Duas ou mais unidades militares se refazem nela: onde estão, ou, se estão marchando juntas, a caminho do mesmo ponto. |

**ACT_ON escolhe a tarefa pelo alvo:**

| Alvo | Quem executa | Tarefa |
|---|---|---|
| Inimigo | Militar | Atacar. |
| Inimigo ou Gaia | Monk | Converter. Ver as regras abaixo. |
| Recurso (árvore, mina, arbusto, animal) | Aldeão | Coletar. |
| Fundação ou prédio próprio danificado | Aldeão | Construir ou consertar. |
| Prédio do time que aceita guarnição | Unidades | Guarnecer. |

**Conversão:**
- precisa de alcance de 9 tiles;
- a chance começa aos 4 s, e aos 10 s a conversão é garantida;
- a unidade passa para **o dono do monk**;
- depois de converter, o monk descansa 60 s;
- prédios e monks não podem ser convertidos.

**Validação.** Tudo é conferido no momento da execução:
- todas as unidades do comando têm de ser suas e estar vivas;
- o alvo tem de estar à vista do time;
- BUILD só aceita terreno que o time está vendo agora (sob o fog, a resposta
  revelaria o que foi construído ali);
- os recursos só são cobrados se o comando for aceito.

---

## 12. Tabelas de valores

### 12.1 Motivos de REJECT

| Valor | Nome | Quando |
|---|---|---|
| 1 | `full` | Todos os lugares estão ocupados. |
| 2 | `team_full` | O time pedido está cheio. |
| 3 | `bad_version` | Versão de protocolo diferente. |
| 4 | `game_started` | A partida já começou e o HELLO não traz token. |
| 5 | `invalid_team` | `team` não é 0, 1 nem 2. |
| 6 | `observers_disabled` | Observador num servidor sem `--allow-observers`. |
| 7 | `invalid_player` | O observador pediu um jogador que não existe. |

### 12.2 Códigos de resultado (CMD_RESULT)

| Valor | Nome | Quando |
|---|---|---|
| 0 | `ok` | Aceito. |
| 1 | `not_owner` | Alguma unidade ou prédio do comando não é seu (de aliado também não), ou está morto. Observadores sempre recebem este código. |
| 2 | `target_not_visible` | O alvo não está à vista do time. Isso impede sondar o fog com comandos. |
| 3 | `friendly_target` | Atacar ou converter um aliado. |
| 4 | `cant_afford` | Faltam recursos. |
| 5 | `invalid_position` | Fora do mapa, terreno fora da vista do time ou lugar bloqueado. |
| 6 | `invalid_type` | Tipo que essas unidades não constroem ou esse prédio não treina; não é prédio; pesquisa desconhecida. |
| 7 | `no_task` | As unidades não têm o que fazer com esse alvo. |
| 8 | `not_running` | A partida não começou ou o jogador já foi derrotado. |
| 9 | `invalid_command` | Sem unidades, tipo de comando desconhecido, mais de 200 unidades, unidade guarnecida, postura ou formação inválida. |
| 10 | `not_available` | Prédio não terminado; pesquisa indisponível. |
| 11 | `cant_convert` | O alvo é um prédio ou um monk, ou o monk está descansando. |

### 12.3 Eventos (EVENT)

| `type` | Evento | `a` | `b` | `c` | `d` | Quem recebe |
|---|---|---|---|---|---|---|
| 1 | Converted | id da unidade | tipo | dono anterior | novo dono | Os dois donos e quem tem a unidade em vista. |
| 2 | PlayerDefeated | jogador | | | | Todos. |
| 3 | PlayerConnection | jogador | `1` voltou / `0` caiu | | | Todos. |

### 12.4 `kind` (HELLO)

| Valor | Tipo |
|---|---|
| 0 | Tela (freeaoe `--connect`). |
| 1 | API (bot). |
| 2 | Observador (`watch` obrigatório). |

### 12.5 Postura (`param` do STANCE e `stance` no snapshot)

| Valor | Postura |
|---|---|
| 0 | Agressiva. |
| 1 | Defensiva. |
| 2 | Parada (não sai do lugar). |
| 3 | Sem ataque. |

### 12.6 `flags` da unidade

| Bit | Máscara | Significado |
|---|---|---|
| 0 | `0x01` | Própria. Os 14 bytes extras vêm. |
| 1 | `0x02` | De um aliado. |
| 2 | `0x04` | De um inimigo. |
| 3 | `0x08` | De Gaia. |
| 4 | `0x10` | É prédio. |
| 5 | `0x20` | Está guarnecida. |
| 6 | `0x40` | Está morrendo. |

### 12.7 `actionType`

| Valor | Ação |
|---|---|
| 0 | Nenhuma (parada). |
| 1 | Movendo. |
| 2 | Sendo posicionada no mapa. |
| 3 | Construindo. |
| 4 | Coletando. |
| 5 | Entregando recurso. |
| 6 | Atacando. |
| 7 | Voando (projétil). |
| 8 | Guarnecendo. |
| 9 | Convertendo. |

### 12.8 `unitState`

| Valor | Estado |
|---|---|
| 0 | Parada. |
| 1 | Andando. |
| 2 | Trabalhando. |
| 3 | Carregando recurso. |
| 4 | Indo até o alvo. |
| 5 | Atacando. |

### 12.9 `carryType`

| Valor | Recurso |
|---|---|
| 0 | Comida. |
| 1 | Madeira. |
| 2 | Pedra. |
| 3 | Ouro. |
| `0xFF` | Nenhum. |

### 12.10 Ids de tipo úteis (AoC)

| Id | Unidade |
|---|---|
| 83 | Aldeão (homem). |
| 293 | Aldeã (mulher). |
| 70 | Casa. |
| 109 | Centro da cidade. |
| 125 | Monk. |
| 74 | Milícia. |
| 12 | Quartel. |
| 562 | Acampamento de madeira. |
| 68 | Moinho. |
| 584 | Acampamento de mineração. |

O aldeão **muda de `typeId` conforme a tarefa**. Para reconhecer um aldeão,
compare com todos estes ids:

`83, 293, 56, 57, 118, 120, 122, 123, 124, 156, 212, 214, 216, 218, 220, 222, 259, 354, 579, 581, 590, 592`

Os demais ids estão no `.dat` do jogo, e o Advanced Genie Editor mostra
todos.

### 12.11 Formação (`param` do FORMATION e `formation` no snapshot)

| Valor | Formação |
|---|---|
| 0 | Linha (o padrão). Corpo a corpo na frente, à distância atrás, monges e armas de cerco no fundo. |
| 1 | Caixa: corpo a corpo por fora, à distância por dentro deles, apoio no meio. |
| 2 | Espaçada: a Linha com as unidades afastadas (contra dano em área). |
| 3 | Flanco: a Linha dividida em dois grupos lado a lado. |

Toda unidade militar começa em Linha. Quando duas ou mais unidades militares
recebem um MOVE, elas se formam onde estão, na formação da unidade de menor
id, e depois marcham na velocidade da mais lenta. Uma unidade que recebe
outra ordem, ou ataca, sai da formação. Aldeões, navios e uma unidade
sozinha andam como antes.

---

## 13. Observadores

Um observador recebe **exatamente** o que um jogador recebe: snapshots,
terreno e eventos. Ele não ocupa lugar na partida e não dá ordens: todo
COMMAND dele volta `not_owner`.

Para entrar como observador:
1. O servidor precisa ter sido iniciado com `--allow-observers`.
2. O HELLO vai com `kind = 2` e o byte `watch` com o id do jogador:

   ```
   ...cabeçalho...  03 00 41 6e 61  02  00  01       name="Ana", kind=2, team=0, watch=1
   ```

3. Pela tela: `./build/freeaoe --connect=127.0.0.1:27015 --watch=1`.

---

## 14. Log da partida

O servidor grava `logs/match-AAAAMMDD-HHMMSS.jsonl`, uma linha JSON por
evento, com `flush` a cada linha. Toda linha tem `ts` (horário com
milissegundos) e `tick` (quadro da simulação).

```json
{"ts":"2026-12-28T22:59:23.337+00:00","tick":16,"event":"command","player":2,"name":"Python","team":2,"client":"api","addr":"127.0.0.1:53103","seq":2,"cmd":"BUILD","args":{"units":[10],"type":70,"x":59,"y":29,"orientation":0},"result":"ok","reason":null,"created":2571}
```

| `event` | Quando |
|---|---|
| `server_open`, `map_ready` | O servidor abriu e o mapa foi gerado. |
| `joined`, `rejected` | Um jogador entrou ou foi recusado. |
| `observer_joined`, `observer_left` | Entrada e saída de observadores. |
| `match_started` | A partida começou. |
| `command` | Todo comando, com `cmd`, `args`, `result` e `reason` (o `detail` da recusa). |
| `disconnected`, `reconnected`, `abandoned` | Queda (10 s), volta e desistência por ausência (120 s). |
| `converted` | Conversão, com `monk`, `unit`, `type`, `from` e `to`. |
| `player_defeated`, `game_over` | Derrota de um jogador e fim da partida. |

Para ver o log formatado enquanto a partida roda:

```sh
python3 tools/netclient/show_log.py logs --follow
```

---

## 15. Cliente mínimo (só socket UDP)

Este exemplo mostra o protocolo sem nenhuma biblioteca, só com socket UDP e
empacotamento de bytes. Ele está em Python por ser curto, mas cada linha tem
equivalente direto em qualquer linguagem. O exemplo:
1. entra na partida;
2. confirma as mensagens confiáveis;
3. monta os snapshots;
4. seleciona um aldeão;
5. manda um MOVE e imprime o CMD_RESULT.

Para simplificar, mensagens confiáveis fora de ordem são descartadas (o
servidor reenvia) e `ackBits` vai sempre 0.

```python
import socket, struct, time

SERVER = ("127.0.0.1", 27015)
HEADER = struct.Struct("<IBBHIIII")     # magic, version, type, reserved, token, seq, ack, ackBits
VILLAGERS = {83, 293, 56, 57, 118, 120, 122, 123, 124, 156, 212, 214, 216, 218, 220, 222, 259, 354, 579, 581, 590, 592}

sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
sock.settimeout(0.05)
token = 0          # vem no WELCOME
next_seq = 1       # nosso próximo seq confiável
received = 0       # maior seq do servidor recebido em ordem (vai no campo ack)
pending = {}       # seq -> [datagrama, última vez enviado]

def send(msg_type, payload=b"", reliable=False):
    global next_seq
    seq = 0
    if reliable:
        seq, next_seq = next_seq, next_seq + 1
    datagram = HEADER.pack(0x454F4146, 2, msg_type, 0, token, seq, received, 0) + payload
    if reliable:
        pending[seq] = [datagram, time.monotonic()]
    sock.sendto(datagram, SERVER)

def string(text):
    data = text.encode()
    return struct.pack("<H", len(data)) + data

def receive():
    """Lê um datagrama; devolve (type, payload) para processar, ou None."""
    global received
    try:
        data, _ = sock.recvfrom(2048)
    except socket.timeout:
        data = None
    now = time.monotonic()
    for seq, entry in pending.items():                 # reenvio a cada 200 ms
        if now - entry[1] >= 0.2:
            sock.sendto(entry[0], SERVER)
            entry[1] = now
    if not data or len(data) < 24:
        return None
    magic, version, msg_type, _, _, seq, ack, _ = HEADER.unpack_from(data)
    if magic != 0x454F4146 or version != 2:
        return None
    for s in [s for s in pending if s <= ack]:         # confirmados pelo servidor
        del pending[s]
    if seq:                                            # mensagem confiável
        in_order = seq == received + 1
        if in_order:
            received = seq
        send(5)                                        # ACK
        if not in_order:
            return None                                # duplicata ou fora de ordem
    return msg_type, data[24:]

def parse_units(snapshot):
    """Pula os campos do snapshot até a lista de unidades (seção 10.2)."""
    o = 34                                             # number..age
    (n,) = struct.unpack_from("<H", snapshot, o); o += 2 + 2 * n          # techs
    n = snapshot[o]; o += 1 + 4 * n                                        # players
    o += 4                                                                 # visCols, visRows
    (n,) = struct.unpack_from("<I", snapshot, o); o += 4 + 3 * n          # visibilidade RLE
    (n,) = struct.unpack_from("<H", snapshot, o); o += 2
    units = []
    for _ in range(n):
        uid, type_id, owner, flags, x, y = struct.unpack_from("<IHBBff", snapshot, o)
        units.append((uid, type_id, flags, x, y))
        o += 63 if flags & 1 else 49
    return units

# 1. HELLO até chegar o WELCOME
last_hello = 0
while not token:
    if time.monotonic() - last_hello > 0.5:
        send(1, string("RawBot") + bytes([1, 0]))     # kind=1 (API), team=0
        last_hello = time.monotonic()
    msg = receive()
    if msg and msg[0] == 10:
        token = struct.unpack_from("<I", msg[1], 4)[0]
        print("WELCOME: jogador", msg[1][0], "time", msg[1][1])
    elif msg and msg[0] == 11:
        raise SystemExit("REJECT %d: %s" % (msg[1][0], msg[1][3:].decode()))

# 2. Esperar o START e o primeiro snapshot completo
fragments, fragment_id, units = {}, 0, None
started, last_ping = False, 0
while units is None:
    if time.monotonic() - last_ping > 1:
        send(3, struct.pack("<I", 0))                 # PING: mantém a sessão viva
        last_ping = time.monotonic()
    msg = receive()
    if not msg:
        continue
    if msg[0] == 13:
        print("START")
        started = True
    elif msg[0] == 14 and started:                     # SNAPSHOT_FRAGMENT
        fid, index, count = struct.unpack_from("<IHH", msg[1])
        if fid != fragment_id:
            fragments, fragment_id = {}, fid
        fragments[index] = msg[1][8:]
        if len(fragments) == count:
            units = parse_units(b"".join(fragments[i] for i in range(count)))

# 3. "Selecionar" um aldeão: escolher o id dele
uid, _, _, x, y = next(u for u in units if u[2] & 1 and u[1] in VILLAGERS)
print("aldeão", uid, "em", round(x, 1), round(y, 1))

# 4. MOVE (type 1) dois tiles para a direita
command = struct.pack("<IBBHHIffH", 1, 1, 0, 0, 0, 0, x + 2, y, 1) + struct.pack("<I", uid)
send(2, command, reliable=True)
while True:
    msg = receive()
    if msg and msg[0] == 16:                           # CMD_RESULT
        command_id, code = struct.unpack_from("<IB", msg[1])
        (length,) = struct.unpack_from("<H", msg[1], 9)
        print("resultado do comando", command_id, ": código", code, msg[1][11:11 + length].decode())
        break

send(4)                                                # BYE
```

---

## Apêndice: bibliotecas prontas

As bibliotecas abaixo implementam tudo o que está neste documento:
- canal confiável com `ackBits`;
- fragmentos;
- reconexão;
- parsing completo do snapshot.

Cada uma tem um exemplo comentado que seleciona um aldeão, move, constrói uma
casa, manda outro aldeão ajudar e treina um aldeão.

| | Biblioteca | Exemplo | Rodar |
|---|---|---|---|
| Python 3 (só stdlib) | [aoe_client.py](../tools/netclient/python/aoe_client.py) | [basic_controls.py](../tools/netclient/python/basic_controls.py) | `python3 tools/netclient/python/basic_controls.py --name Ana --team 2` |
| C# (.NET 10), orientada a objetos ([guia](../tools/netclient/csharp/README.pt-BR.md)) | [FreeAoe](../tools/netclient/csharp/FreeAoe) | [BasicControls](../tools/netclient/csharp/BasicControls/Program.cs) | `dotnet run --project tools/netclient/csharp/BasicControls -- --name Bia --team 1` |

Para ver tudo junto, use
`tools/netclient/run_demo.sh [--port=27015] [--game-sample=arabia]`. O script
abre:
- o servidor (espectador);
- o bot C# como jogador 1 e o bot Python como jogador 2;
- uma janela que vê o que cada jogador vê.

O log da partida aparece formatado no terminal.
