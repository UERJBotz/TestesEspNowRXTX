# Teste de latencia e qualidade do sinal entre ESP32-C3

Sketch Arduino para testar dois ESP32-C3 usando ESP-NOW, sem roteador. Um envia
PINGs e mede o tempo de ida e volta (RTT); o outro responde. O RSSI da recepcao
e medido nos dois sentidos, e o iniciador contabiliza respostas e perdas.

O LED integrado (`LED_BUILTIN`) fica aceso no iniciador e apagado no respondedor.

## Requisitos

- Duas placas ESP32-C3.
- Arduino IDE com o pacote **esp32 by Espressif Systems 3.x**.
- **USB CDC On Boot: Enabled** para que `Serial` use a porta USB.
- Monitor Serial configurado para **115200 baud**.
- `arduino-cli` e `make` (opcional, para usar os comandos abaixo).

## Usando Make

Na raiz do projeto:

```sh
make core
make compile ROLE=initiator
make upload PORT=/dev/ttyACM0 ROLE=initiator
make upload PORT=/dev/ttyACM1 ROLE=responder
make monitor PORT=/dev/ttyACM0
```

`make core` lista os cores já instalados no Arduino IDE Flatpak; não instala
nem atualiza pacotes.

Troque as portas pela identificação de cada placa. No Linux, podem aparecer
como `/dev/ttyUSB0`; no Windows, use, por exemplo, `COM3`. `ROLE` aceita
`initiator` ou `responder` e é aplicado pelo Makefile sem editar o sketch.
O FQBN padrão e `esp32:esp32:esp32c3:CDCOnBoot=cdc`, que habilita USB CDC no
boot. Se usar o Arduino IDE para gravar, selecione **Tools > USB CDC On Boot >
Enabled**.

O Makefile usa por padrao o `arduino-cli` incluído no Arduino IDE Flatpak
(`cc.arduino.IDE2`). Para usar outro executavel, passe
`ARDUINO_CLI=arduino-cli`.

## Selecao automatica de canal

O sketch desta pasta usa canal fixo. Para testar uma versao separada que
seleciona o canal entre 1, 6 e 11 no inicio, use
[teste_auto_canal](../teste_auto_canal/README.md). O iniciador escolhe o canal
com menos redes Wi-Fi visiveis; o respondedor percorre os canais ate encontra-lo.

## Configuracao

1. Grave uma placa com `ROLE=initiator` e a outra com `ROLE=responder`.
2. O canal inicial e 6; mantenha o mesmo canal nas duas placas.
3. Abra os Monitores Seriais em 115200 baud.

O iniciador envia PINGs por broadcast ESP-NOW; nao e necessario preencher
MACs. O respondedor responde diretamente ao MAC de origem do PING. Os dois
dispositivos precisam estar no mesmo canal. Para trocar durante o teste, envie
`c <canal>` no Monitor Serial de cada placa, por exemplo `c 11`. O comando
aceita canais de 1 a 13. Como a mudanca e local, ajuste as duas placas; entre
os comandos, a comunicacao pode ficar interrompida.

## Resultados

O iniciador exibe a cada 10 segundos:

- RTT medio, minimo e maximo. E o tempo de ida e volta; nao e latencia
  unidirecional.
- RSSI do PONG recebido localmente e RSSI do PING medido pela outra placa.
- Quantidade de respostas e perda percentual na janela.

O respondedor exibe a quantidade de PINGs recebidos e o RSSI observado. RSSI
mais proximo de 0 dBm indica sinal mais forte (por exemplo, -45 dBm e melhor
que -80 dBm). Compare resultados em diferentes distancias e posicoes, sem
mudar o canal durante uma rodada.

## Ajustar potencia de transmissao

No Monitor Serial aberto com `make monitor` (115200 baud, modo raw), envie
`p 12` e pressione Enter para
limitar a potencia TX do ESP conectado a 12 dBm. Valores inteiros de 2 a 20
dBm sao aceitos; o limite inicial e 20 dBm. O ajuste e imediato e nao exige
recompilar ou reiniciar.
No modo raw, o terminal pode nao ecoar o texto digitado; aguarde a confirmacao
impressa pelo ESP.

Para medir apenas o efeito no PING, mantenha o respondedor em 20 dBm e reduza
a potencia do iniciador em etapas (por exemplo, 20, 16, 12, 8 e 4 dBm). Aguarde
uma janela de relatorio após cada ajuste. O RSSI do PING, medido no respondedor
e mostrado no relatorio do iniciador, deve cair; o RSSI do PONG ajuda a
verificar o sentido contrario. Para testar o outro sentido, reduza a potencia
do respondedor. A API configura um limite maximo; a potencia efetiva pode ser
menor e depende do radio, da modulacao e das regras locais.

RSSI de recepcao normalmente e negativo. Com as antenas muito proximas, o
receptor pode saturar e a leitura deixa de ser confiavel; use distancia ou um
atenuador RF apropriado para esses ensaios.

Se ambos mostrarem `RX callback: 0`, confira que uma placa está como iniciador,
a outra como respondedor e que ambas estão no mesmo canal. `pacotes ignorados`
maior que zero indica que chegaram frames, mas nao corresponderam ao protocolo
ou ao papel esperado; grave a versao atual do sketch nas duas placas.

Os testes usam pacotes pequenos e uma frequencia de um PING por segundo; os
resultados caracterizam esse cenario e nao representam throughput maximo.
