# ESP-NOW com selecao automatica de canal

Este sketch alternativo testa dois ESP32-C3 usando ESP-NOW. O iniciador faz um
scan das redes Wi-Fi visiveis e escolhe o menos ocupado entre os canais 1, 6 e
11. O respondedor alterna entre esses canais ate receber o anuncio do
iniciador; entao ambos fixam o canal e comecam o teste de RTT, perda de pacotes
e RSSI.

O LED integrado (`LED_BUILTIN`) fica aceso no iniciador e apagado no respondedor.

Na raiz do projeto, grave um dispositivo de cada vez:

```sh
make upload SKETCH_DIR=teste_auto_canal PORT=/dev/ttyACM0 ROLE=initiator
make upload SKETCH_DIR=teste_auto_canal PORT=/dev/ttyACM1 ROLE=responder
make monitor PORT=/dev/ttyACM0
make monitor PORT=/dev/ttyACM1
```

Grave esta versao nos dois ESP32; nao misture com o firmware anterior, pois o
formato dos pacotes ESP-NOW foi atualizado.

Troque as portas conforme necessario. A ordem de inicializacao dos dispositivos
nao importa; o respondedor fica procurando ate encontrar o iniciador. O scan
acontece apenas ao iniciar, portanto reinicie os dois dispositivos para
escolher novamente o canal. A escolha considera redes Wi-Fi detectaveis, nao
mede toda a interferencia de radio.

Ao conectar, o iniciador varre automaticamente os limites TX 20, 17, 14, 11,
8, 5 e 2 dBm. Cada etapa dura cerca de 7 segundos. O respondedor acompanha a
potencia indicada nos PINGs. Ao final, o iniciador escolhe a etapa com maior
RSSI medio bidirecional entre aquelas com pelo menos tres respostas; em empate,
prefere a potencia maior quando a diferenca e de ate 1 dB. A busca demora cerca
de 50 segundos e pode ser repetida no iniciador enviando `a`. RSSI positivo ou
instavel com as placas muito proximas pode indicar saturacao; nesse caso, afaste
as placas antes de usar a busca para comparar os niveis.

O comando manual `p <dBm>` (faixa de 2 a 20) no iniciador cancela a busca e
ajusta os dois transmissores; o respondedor acompanha o valor anunciado nos
PINGs. A saida informa o limite efetivo reportado pelo driver. Isso ajusta o
limite de potencia TX do radio, nao um atenuador RF externo.

Tambem e possivel escolher a taxa PHY ao compilar. Grave os dois dispositivos
com o mesmo valor; taxas diferentes impedem a comunicacao:

```sh
make upload SKETCH_DIR=teste_auto_canal PORT=/dev/ttyACM0 ROLE=initiator PHY_RATE=1M
make upload SKETCH_DIR=teste_auto_canal PORT=/dev/ttyACM1 ROLE=responder PHY_RATE=1M
```

`PHY_RATE` aceita `1M`, `2M`, `5M5` (5,5 Mbps) ou `11M`; o padrao e `1M`.
Comece por 1 Mbps e compare RTT, perda de pacotes e RSSI ao aumentar a taxa.
Taxas maiores podem reduzir alcance/confiabilidade. O controle usa taxas
legadas ESP-NOW e nao altera o canal selecionado automaticamente.

O sketch original `teste_latencia_sinal` continua usando canal fixo; este
sketch e a alternativa para negociacao automatica entre os canais 1, 6 e 11.
