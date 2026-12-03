# HARNESS_SPEC.md

Especificação do que o app **pd-repente** efetivamente envia ao modelo e do que faz com a
resposta — para reprodução fiel em um harness de avaliação Python externo.

**Escopo:** apenas o caminho `prompt → HTTP → resposta`. Não cobre `/pds`, `/arrange` nem o
motor Lua, que nunca tocam a rede.

**Base:** branch `fix/patch-validator` (criado a partir de `develop` após o merge do PR #5,
`feat/prompt-normalizer`), que inclui `Source/RepentePd/Bridge/PatchValidator.{h,cpp}` e o
gancho correspondente em `Source/PluginProcessor.cpp`. Todas as afirmações abaixo citam arquivo e linha. Onde não pude
confirmar por leitura de código, está marcado **INCERTO**.

---

## 1. MONTAGEM DA REQUISIÇÃO

### 1.1 Pontos de entrada

Existem exatamente três chamadas a `Bridge::send` em todo o repositório:

| Origem | Linha | `analyzeOnly` | `audioContext` |
|---|---|---|---|
| Texto livre no prompt bar | [PromptInput.cpp:801](../Source/RepentePd/UI/PromptInput.cpp#L801) | `false` | vazio |
| `/analyze <pergunta>` | [PromptInput.cpp:379](../Source/RepentePd/UI/PromptInput.cpp#L379) | `true` | vazio |
| `/listen [prompt]` | [PromptInput.cpp:345](../Source/RepentePd/UI/PromptInput.cpp#L345) | `true` se prompt vazio ([:322](../Source/RepentePd/UI/PromptInput.cpp#L322)) | texto espectral |

Assinatura: `Bridge::send(prompt, analyzeOnly, onDone, audioContext)` —
[Bridge.h:27-30](../Source/RepentePd/Bridge/Bridge.h#L27-L30).

**`SugarExpander` NÃO participa do caminho LLM.** Ele só é chamado para formas de seta
([PromptInput.cpp:735](../Source/RepentePd/UI/PromptInput.cpp#L735)) e para `/pds`
([PromptInput.cpp:768](../Source/RepentePd/UI/PromptInput.cpp#L768)); o texto livre cai
direto em `bridge->send(msg)` na linha 801, sem passar por `SugarExpander` nem por
`CommandParser`. O diagrama de fluxo em `CLAUDE.md` ("PromptInput → SugarExpander →
CommandParser → Bridge") está incorreto para o caminho da rede. O harness não deve
implementar expansão de açúcar sintático.

### 1.2 Ordem exata das mensagens

Construída em [Bridge.cpp:57-82](../Source/RepentePd/Bridge/Bridge.cpp#L57-L82):

```
[0]   {"role":"system",    "content": <contexto>}      # somente se <contexto> não vazio (Bridge.cpp:58-59)
[1..] {"role":"user"|"assistant", ...}                 # histórico, em ordem cronológica (Bridge.cpp:79-80)
[n]   {"role":"user",      "content": <wrappedPrompt>} # turno novo (Bridge.cpp:82)
```

A mensagem de sistema vem **antes** do histórico, não depois. Só existe uma mensagem
`system` por requisição.

### 1.3 Texto literal de todo prefixo/wrapper

**Não existe system prompt estático.** O app não envia nenhuma instrução fixa ("responda em
formato Pd", "não use markdown" etc.). O único conteúdo `system` é o canvas e/ou o
contexto espectral. O comentário em
[PdParser.cpp:151](../Source/RepentePd/Bridge/PdParser.cpp#L151) menciona "despite the
system prompt asking them not to", mas nenhum system prompt desse tipo existe no código
atual (busca por `temperature|top_p|...` e leitura integral de `Bridge.cpp` /
`*Provider.cpp` não encontrou nenhum literal de instrução).

#### (a) Prefixo do canvas

[Bridge.cpp:47-49](../Source/RepentePd/Bridge/Bridge.cpp#L47-L49) — aplicado **somente** se
o canvas serializado for não-vazio:

```
Current canvas (authoritative; supersedes any patch text earlier in this conversation):
<texto pd-file>
```

Literal exato (concatenação de duas string literals adjacentes em C++, sem espaço extra):
`"Current canvas (authoritative; supersedes any patch text earlier in this conversation):\n"`.

O `<texto pd-file>` vem de `Canvas::patch.getCanvasContent()`
([CanvasSerializer.cpp:12-18](../Source/RepentePd/Bridge/CanvasSerializer.cpp#L12-L18)), que
retorna string vazia se `canvas == nullptr` **ou** `canvas->objects.empty()`
([CanvasSerializer.cpp:15](../Source/RepentePd/Bridge/CanvasSerializer.cpp#L15)). É o binbuf
do libpd, portanto **inclui subpatches, graphs e arrays** — a afirmação de `CLAUDE.md` de
que o serializer é "top-level only" está desatualizada; ver a decisão registrada em
[.paul/PROJECT.md](../apps/pd-repente/.paul/PROJECT.md) ("CanvasSerializer delegates to
`patch.getCanvasContent()` (libpd binbuf) | 07-01").

#### (b) Contexto de áudio

[Bridge.cpp:50-51](../Source/RepentePd/Bridge/Bridge.cpp#L50-L51):

```cpp
context += (context.isNotEmpty() ? "\n" : "") + audioContext;
```

Consequência não-óbvia da ordem das operações: o prefixo do canvas em 47-49 é avaliado
**antes** desta linha. Portanto, com canvas vazio e `/listen` ativo, a mensagem `system`
é apenas a linha espectral, **sem** prefixo algum.

Formato literal do `audioContext`
([SpectralAnalyzer.cpp:137-153](../Source/RepentePd/SpectralAnalyzer.cpp#L137-L153)):

```
spectral: sub=0.42 low=1.00 mid=0.31 hmid=0.08 high=0.02 | peaks: 220Hz 440Hz 1760Hz
```

- cinco bandas, sempre presentes, `juce::String(v, 2)` = duas casas decimais
  ([SpectralAnalyzer.cpp:139](../Source/RepentePd/SpectralAnalyzer.cpp#L139));
- sufixo ` | peaks:` seguido de até 3 frequências, cada uma `" " + int(hz) + "Hz"`,
  omitido se não houver picos
  ([SpectralAnalyzer.cpp:147-151](../Source/RepentePd/SpectralAnalyzer.cpp#L147-L151)).

#### (c) Prompt default de `/listen` sem argumento

[PromptInput.cpp:327](../Source/RepentePd/UI/PromptInput.cpp#L327), literal:

```
I just heard the audio output of this Pure Data patch. Describe the spectral content and suggest how to improve it.
```

Escrito assim de propósito para conter "Pure Data" e passar intacto pelo `PromptNormalizer`
([PromptInput.cpp:324-326](../Source/RepentePd/UI/PromptInput.cpp#L324-L326)).

### 1.4 Efeito exato do PromptNormalizer

Aplicado em [Bridge.cpp:64-65](../Source/RepentePd/Bridge/Bridge.cpp#L64-L65), **condicional
à flag `repente_rewrite`** (default `true`, [SettingsFile.h:197](../Source/Utility/SettingsFile.h#L197)):

```cpp
bool const rewrite = SettingsFile::getInstance()->getProperty<bool>("repente_rewrite");
juce::String const wrappedPrompt = rewrite ? PromptNormalizer::normalize(prompt) : prompt;
```

`normalize` é aplicado a **todos** os três pontos de entrada, inclusive `/analyze` e
`/listen`.

#### Algoritmo de classificação — `classify()`, [PromptNormalizer.cpp:152-184](../Source/RepentePd/Bridge/PromptNormalizer.cpp#L152-L184)

Avaliado nesta ordem, primeira regra que casa vence. Entrada é `prompt.trim()`.

| # | Teste | Intent |
|---|---|---|
| 0 | string vazia após trim | `AlreadyQualified` (retorna o **original**, não o trimmed — [:189](../Source/RepentePd/Bridge/PromptNormalizer.cpp#L189)) |
| 1 | contém *palavra inteira* `pure data`, `puredata`, `plugdata` ou `pd` (case-insensitive) | `AlreadyQualified` — [:157-159](../Source/RepentePd/Bridge/PromptNormalizer.cpp#L157-L159) |
| 2 | contém palavra inteira `convert`, `translate` ou `port` | `Convert` — [:163-165](../Source/RepentePd/Bridge/PromptNormalizer.cpp#L163-L165) |
| 3 | termina em `?` | `Analyze` — [:169](../Source/RepentePd/Bridge/PromptNormalizer.cpp#L169) |
| 4 | começa com palavra `what`, `how`, `why`, `explain`, `describe`, `analyze`, `analyse`, `tell me about` | `Analyze` — [:171-175](../Source/RepentePd/Bridge/PromptNormalizer.cpp#L171-L175) |
| 5 | começa com palavra `add`, `insert`, `append`, `connect`, `remove`, `delete`, `change`, `replace`, `modify`, `set` | `Modify` — [:177-181](../Source/RepentePd/Bridge/PromptNormalizer.cpp#L177-L181) |
| 6 | caso contrário | `Create` — [:183](../Source/RepentePd/Bridge/PromptNormalizer.cpp#L183) |

"Palavra inteira" = fronteira em ambos os lados, onde caractere de palavra é
`isLetterOrDigit || '_'` — [`containsWord`](../Source/RepentePd/Bridge/PromptNormalizer.cpp#L19-L36) e
[`startsWithWord`](../Source/RepentePd/Bridge/PromptNormalizer.cpp#L39-L44). É isso que impede
`pd` de casar dentro de `update` / `speed`
([RepentePdTests.h:975-981](../Tests/RepentePdTests.h#L975-L981)).

Nota: `tell me about` é passado a `startsWithWord`, que faz `lower.startsWith(word)` seguido
de checagem de fronteira **no fim da frase inteira** — funciona porque a frase contém
espaços, mas o mecanismo é prefix-match, não tokenização.

#### Transformações — `normalize()`, [:186-199](../Source/RepentePd/Bridge/PromptNormalizer.cpp#L186-L199)

**`AlreadyQualified`** → retorna `prompt` byte-idêntico, sem trim
([:192](../Source/RepentePd/Bridge/PromptNormalizer.cpp#L192)).

**`Create`** — [`createForm`, :72-110](../Source/RepentePd/Bridge/PromptNormalizer.cpp#L72-L110):

1. Remove repetidamente (loop, até não casar mais) qualquer prefixo desta lista, na ordem
   dada — frases longas primeiro:
   `can you write`, `can you create`, `can you make`, `can you build`, `can you generate`,
   `can you implement`, `i want you to`, `i want`, `i need`, `give me`, `please`,
   `write`, `create`, `make`, `build`, `generate`, `implement`, `do`
   ([:75-93](../Source/RepentePd/Bridge/PromptNormalizer.cpp#L75-L93)).
2. Remove **uma** ocorrência de `me` ou `us` no início do que sobrou
   ([:95-100](../Source/RepentePd/Bridge/PromptNormalizer.cpp#L95-L100)).
   Cuidado: usa `rest.substring(2)` fixo — correto para ambos, que têm 2 chars.
3. Se sobrou vazio, volta ao texto original ([:101](../Source/RepentePd/Bridge/PromptNormalizer.cpp#L101)).
4. `lowerFirst`: minúscula a primeira letra, **exceto** se os dois primeiros chars forem
   maiúsculos (protege siglas: `FM`, `SC`) — [:54-61](../Source/RepentePd/Bridge/PromptNormalizer.cpp#L54-L61).
5. Se o resto começa com palavra `that`, `which` ou `to` →
   `"Create a Pure Data patch " + body`; caso contrário →
   `"Write a Pure Data patch for " + body` ([:104-109](../Source/RepentePd/Bridge/PromptNormalizer.cpp#L104-L109)).
6. `ensurePeriod`: `trimEnd()` e acrescenta `.` se o último char não for `.`, `?` ou `!`
   ([:65-70](../Source/RepentePd/Bridge/PromptNormalizer.cpp#L65-L70)).

**`Modify`** — [`modifyForm`, :112-126](../Source/RepentePd/Bridge/PromptNormalizer.cpp#L112-L126):

- Se começa com `add` (ou `insert`) **e** a frase minúscula **não** contém a substring
  `" to "` → `"Add " + lowerFirst(resto) + " to the Pure Data patch"` + `ensurePeriod`.
  O corte do verbo é por índice fixo: `substring(3)` para `add`, `substring(6)` para
  `insert` ([:121](../Source/RepentePd/Bridge/PromptNormalizer.cpp#L121)).
- Caso contrário → `"In this Pure Data patch, " + lowerFirst(frase)` + `ensurePeriod`
  ([:125](../Source/RepentePd/Bridge/PromptNormalizer.cpp#L125)).

**`Analyze`** — [`analyzeForm`, :128-137](../Source/RepentePd/Bridge/PromptNormalizer.cpp#L128-L137):

- Se contém a palavra `this patch` → substitui **todas** as ocorrências (case-insensitive,
  `replace(..., true)`) por `this Pure Data patch` e aplica `upperFirst`. Sem `ensurePeriod`.
- Senão, se contém `the patch` → idem com `the Pure Data patch`.
- Senão → `"In Pure Data, " + lowerFirst(frase)` + `ensurePeriod`.

**`Convert`** — [`convertForm`, :139-148](../Source/RepentePd/Bridge/PromptNormalizer.cpp#L139-L148):

- Destaca o terminador final (`.`/`?`/`!`) se houver, `upperFirst` no corpo, e devolve
  `corpo + " to Pure Data" + (terminador ou ".")`.

#### Tabela entrada → saída (verificada pelos testes)

Casos abaixo são asserções literais em
[Tests/RepentePdTests.h:958-1031](../Tests/RepentePdTests.h#L958-L1031) — use-os como
fixtures de regressão do harness.

| Entrada | Intent | Saída |
|---|---|---|
| `Write a Pure Data patch for a simple FM synthesizer with a sine carrier modulated by another sine oscillator.` | AlreadyQualified | idêntica |
| `Create a Pure Data patch that implements Karplus-Strong plucked string synthesis.` | AlreadyQualified | idêntica |
| `Explain Pd FM to beginner` | AlreadyQualified | idêntica |
| `Convert SC Saw+RLPF to Pd` | AlreadyQualified | idêntica |
| `What does Pd noise+bp~ do?` | AlreadyQualified | idêntica |
| `make it plugdata` | AlreadyQualified | idêntica |
| `make an FM synth` | Create | `Write a Pure Data patch for an FM synth.` |
| `please write me a granular sampler` | Create | `Write a Pure Data patch for a granular sampler.` |
| `FM synth with two sine oscillators` | Create | `Write a Pure Data patch for FM synth with two sine oscillators.` |
| `that implements Karplus-Strong` | Create | `Create a Pure Data patch that implements Karplus-Strong.` |
| `add reverb` | Modify | `Add reverb to the Pure Data patch.` |
| `connect the osc to the dac` | Modify | `In this Pure Data patch, connect the osc to the dac.` |
| `what does this patch do?` | Analyze | `What does this Pure Data patch do?` |
| `what does noise+bp~ do?` | Analyze | `In Pure Data, what does noise+bp~ do?` |
| `convert this SC saw` | Convert | `Convert this SC saw to Pure Data.` |
| `` (vazia) | — | `` |
| `   ` | — | `   ` (preservada, inclusive espaços) |

**Assimetria crítica para o harness:** o histórico guarda o prompt **original**, não o
normalizado — [Bridge.cpp:140](../Source/RepentePd/Bridge/Bridge.cpp#L140) empurra `prompt`,
não `wrappedPrompt`. Numa conversa de N turnos, apenas o turno corrente aparece
normalizado; todos os turnos `user` anteriores aparecem crus. O harness precisa reproduzir
isso ou os prefixos de contexto divergem a partir do segundo turno.

### 1.5 Histórico

- Só entram turnos cuja resposta o `PdParser` reconheceu; `NO_PATCH` é descartado
  ([Bridge.cpp:136-145](../Source/RepentePd/Bridge/Bridge.cpp#L136-L145)).
- O lado `assistant` armazena `parsed.content` — texto já com fences removidos e preâmbulo
  descartado pelo `PdParser` — não a resposta crua
  ([Bridge.cpp:141](../Source/RepentePd/Bridge/Bridge.cpp#L141)).
- Janela: `MAX_HISTORY_TURNS = 6` ([Bridge.h:59](../Source/RepentePd/Bridge/Bridge.h#L59)),
  aplicada como `size() > MAX_HISTORY_TURNS * 2` sobre a lista plana de mensagens
  ([Bridge.cpp:142-143](../Source/RepentePd/Bridge/Bridge.cpp#L142-L143)) → no máximo 12
  entradas, i.e. 6 pares user/assistant, com descarte pela frente.
- Persistido em `SettingsFile` como JSON só se `repente_persist_history` estiver ligado
  ([Bridge.cpp:228-243](../Source/RepentePd/Bridge/Bridge.cpp#L228-L243)); carregado no
  construtor ([Bridge.cpp:19](../Source/RepentePd/Bridge/Bridge.cpp#L19)).

### 1.6 Parâmetros de sampling

**Só `max_tokens` é enviado.** Uma busca por `temperature|top_p|top_k|"seed"|frequency_penalty|"stop"`
em toda a árvore `Source/` não retorna nenhuma ocorrência. Nem `OpenAIProvider::buildBody`
([OpenAIProvider.cpp:24-40](../Source/RepentePd/Bridge/OpenAIProvider.cpp#L24-L40)) nem
`AnthropicProvider::buildBody`
([AnthropicProvider.cpp:25-77](../Source/RepentePd/Bridge/AnthropicProvider.cpp#L25-L77))
emitem qualquer outro parâmetro de amostragem. Consequência: **a temperatura efetiva é o
default do servidor** (1.0 na OpenAI e na Anthropic; no Ollama, o que estiver no Modelfile).
Para reprodução fiel o harness deve **omitir** esses campos, não fixá-los.

| Parâmetro | Onde é definido | Default |
|---|---|---|
| `max_tokens` | `Config::maxTokens`, [RepenteClient.h:29](../Source/RepentePd/Bridge/RepenteClient.h#L29) | `4096` |
| | `LlmRequest::maxTokens`, [ILlmProvider.h:23](../Source/RepentePd/Bridge/ILlmProvider.h#L23) | `4096` |
| | chave `repente_max_tokens`, [SettingsFile.h:189](../Source/Utility/SettingsFile.h#L189) | `4096` |
| | override por preset (`max_tokens`), [PresetLoader.h:19](../Source/RepentePd/Bridge/PresetLoader.h#L19) | `4096` |
| | comando `/config maxtokens <n>`, [PromptInput.cpp:556-570](../Source/RepentePd/UI/PromptInput.cpp#L556-L570) | — |
| `stream` | hardcoded `false` nos dois provedores, [OpenAIProvider.cpp:34](../Source/RepentePd/Bridge/OpenAIProvider.cpp#L34) / [AnthropicProvider.cpp:58](../Source/RepentePd/Bridge/AnthropicProvider.cpp#L58) | `false` |
| timeout HTTP | `Config::timeoutSec`, [RepenteClient.h:28](../Source/RepentePd/Bridge/RepenteClient.h#L28) | `120` s |
| | chave `repente_timeout_sec` (ver §4), `/config timeout <n>`, [PromptInput.cpp:573-588](../Source/RepentePd/UI/PromptInput.cpp#L573-L588) | — |

O timeout é passado a `juce::URL::InputStreamOptions::withConnectionTimeoutMs`
([RepenteClient.cpp:57](../Source/RepentePd/Bridge/RepenteClient.cpp#L57)); no Windows o
backend WinINet aplica esse mesmo valor a receive/send/data timeouts, logo é um teto para a
requisição inteira, não só para o connect
([RepenteClient.cpp:34-39](../Source/RepentePd/Bridge/RepenteClient.cpp#L34-L39)).

### 1.7 Ordenação de chaves no JSON

`nlohmann::json` (o alias `json` = `basic_json<std::map,...>`) ordena chaves
alfabeticamente na serialização. Portanto o corpo emitido por `body.dump()`
([OpenAIProvider.cpp:39](../Source/RepentePd/Bridge/OpenAIProvider.cpp#L39),
[AnthropicProvider.cpp:76](../Source/RepentePd/Bridge/AnthropicProvider.cpp#L76)) sai como:

- OpenAI: `{"max_tokens":…,"messages":[…],"model":…,"stream":false}`
- Anthropic: `{"max_tokens":…,"messages":[…],"model":…,"stream":false,"system":[…]}`
- cada mensagem: `{"content":…,"role":…}`

Só importa se o harness quiser diff byte-a-byte contra o dump verbose; semanticamente é
irrelevante.

---

## 2. DIFERENÇAS ENTRE PROVEDORES

Duas implementações de `ILlmProvider`
([ILlmProvider.h:30-48](../Source/RepentePd/Bridge/ILlmProvider.h#L30-L48)); a fábrica está
em [RepenteClient.cpp:99-106](../Source/RepentePd/Bridge/RepenteClient.cpp#L99-L106) e o
enum em [RepenteClient.h:20](../Source/RepentePd/Bridge/RepenteClient.h#L20).

### 2.1 Comparação

| | `OpenAIProvider` | `AnthropicProvider` |
|---|---|---|
| arquivo | [OpenAIProvider.cpp](../Source/RepentePd/Bridge/OpenAIProvider.cpp) | [AnthropicProvider.cpp](../Source/RepentePd/Bridge/AnthropicProvider.cpp) |
| endpoint chat | `/v1/chat/completions` — [OpenAIProvider.h:16](../Source/RepentePd/Bridge/OpenAIProvider.h#L16) | `/v1/messages` — [AnthropicProvider.h:19](../Source/RepentePd/Bridge/AnthropicProvider.h#L19) |
| endpoint ping | `/v1/models` — [:17](../Source/RepentePd/Bridge/OpenAIProvider.h#L17) | `/v1/models` — [:20](../Source/RepentePd/Bridge/AnthropicProvider.h#L20) |
| auth | `Authorization: Bearer <key>` — [OpenAIProvider.cpp:21](../Source/RepentePd/Bridge/OpenAIProvider.cpp#L21) | `x-api-key: <key>` — [AnthropicProvider.cpp:22](../Source/RepentePd/Bridge/AnthropicProvider.cpp#L22) |
| header extra | — | `anthropic-version: 2023-06-01` — [AnthropicProvider.cpp:20](../Source/RepentePd/Bridge/AnthropicProvider.cpp#L20), valor em [AnthropicProvider.h:28](../Source/RepentePd/Bridge/AnthropicProvider.h#L28) |
| `max_tokens` | omitido se `<= 0` — [OpenAIProvider.cpp:36-38](../Source/RepentePd/Bridge/OpenAIProvider.cpp#L36-L38) | sempre presente, fallback `4096` — [AnthropicProvider.cpp:57](../Source/RepentePd/Bridge/AnthropicProvider.cpp#L57) |
| system | fica **dentro** de `messages[]` como `{"role":"system"}` — [OpenAIProvider.cpp:26-29](../Source/RepentePd/Bridge/OpenAIProvider.cpp#L26-L29) | **removido** de `messages[]` e içado para campo top-level `system` — [AnthropicProvider.cpp:33-43](../Source/RepentePd/Bridge/AnthropicProvider.cpp#L33-L43) |
| roles consecutivos iguais | preservados como estão | colapsados, conteúdos unidos por `"\n\n"` — [AnthropicProvider.cpp:38-41](../Source/RepentePd/Bridge/AnthropicProvider.cpp#L38-L41) |
| primeira msg `assistant` | permitida | prefixada com stub `{"role":"user","content":"continue"}` — [AnthropicProvider.cpp:46-47](../Source/RepentePd/Bridge/AnthropicProvider.cpp#L46-L47) |
| `cache_control` | **não aplicado** | aplicado, ver §2.3 |

Headers comuns aos dois: `Content-Type: application/json` e `Accept: application/json`
([OpenAIProvider.cpp:18-19](../Source/RepentePd/Bridge/OpenAIProvider.cpp#L18-L19),
[AnthropicProvider.cpp:18-19](../Source/RepentePd/Bridge/AnthropicProvider.cpp#L18-L19)).
Se `apiKey` estiver vazia, **nenhum** header de auth é emitido (ambos).

### 2.2 Shape do body

OpenAI ([OpenAIProvider.cpp:24-40](../Source/RepentePd/Bridge/OpenAIProvider.cpp#L24-L40)):

```json
{
  "max_tokens": 4096,
  "messages": [
    {"content": "Current canvas (authoritative; ...):\n#N canvas ...", "role": "system"},
    {"content": "make an FM synth", "role": "user"},
    {"content": "#N canvas 0 0 450 300 12;\n...", "role": "assistant"},
    {"content": "Add reverb to the Pure Data patch.", "role": "user"}
  ],
  "model": "repente-1",
  "stream": false
}
```

Anthropic ([AnthropicProvider.cpp:49-74](../Source/RepentePd/Bridge/AnthropicProvider.cpp#L49-L74)):

```json
{
  "max_tokens": 4096,
  "messages": [
    {"content": "make an FM synth", "role": "user"},
    {"content": "#N canvas 0 0 450 300 12;\n...", "role": "assistant"},
    {"content": "Add reverb to the Pure Data patch.", "role": "user"}
  ],
  "model": "claude-sonnet-4-6",
  "stream": false,
  "system": [
    {
      "cache_control": {"type": "ephemeral"},
      "text": "Current canvas (authoritative; ...):\n#N canvas ...",
      "type": "text"
    }
  ]
}
```

Múltiplas mensagens `system` (situação que o `Bridge` atual nunca produz — ele cria no
máximo uma) seriam unidas por `"\n\n"` num único texto
([AnthropicProvider.cpp:34-36](../Source/RepentePd/Bridge/AnthropicProvider.cpp#L34-L36)).
O campo `system` é omitido inteiramente se o texto for vazio
([AnthropicProvider.cpp:60](../Source/RepentePd/Bridge/AnthropicProvider.cpp#L60)).

### 2.3 `cache_control` — só no caminho Anthropic

[AnthropicProvider.cpp:60-74](../Source/RepentePd/Bridge/AnthropicProvider.cpp#L60-L74): o
`system` é emitido como **array de um bloco** `{"type":"text","text":…}` com
`"cache_control":{"type":"ephemeral"}` no último (único) bloco. Só o bloco de sistema é
marcado — as mensagens de `messages[]` (histórico incluído) **não** recebem `cache_control`.

Implicações para avaliação, que o harness precisa modelar explicitamente se for comparar
custo entre provedores:

- O cache é prefix-match. Como o canvas muda entre turnos criativos, o hit só ocorre em
  sequências onde o canvas fica estável (`/analyze` encadeado, `/listen` seguido de
  pergunta).
- Prefixos abaixo do mínimo cacheável do modelo (ordem de 1024–4096 tokens conforme o
  modelo) simplesmente não cacheiam, sem erro — comentário em
  [AnthropicProvider.cpp:63-66](../Source/RepentePd/Bridge/AnthropicProvider.cpp#L63-L66).
- **O app não consegue observar se houve hit**: `cache_read_input_tokens` é descartado
  junto com todo o resto de `usage` (§3).

### 2.4 Seleção de provedor e montagem da URL

- `providerFromString`: qualquer string ≠ `"anthropic"` (case-insensitive) vira `OpenAI`
  ([RepenteClient.cpp:117-120](../Source/RepentePd/Bridge/RepenteClient.cpp#L117-L120)).
- `/config provider auto` infere pela URL: contém `anthropic.com` → Anthropic, senão OpenAI
  ([PromptInput.cpp:393-397](../Source/RepentePd/UI/PromptInput.cpp#L393-L397)).
- `buildUrl` ([RepenteClient.cpp:122-139](../Source/RepentePd/Bridge/RepenteClient.cpp#L122-L139)):
  remove barras finais; se a base já termina com o endpoint completo, usa a base como está;
  senão remove um primeiro segmento duplicado (`…/v1` + `/v1/messages` → `…/v1/messages`) e
  concatena. Um prefixo de proxy legítimo (`https://host/api`) sobrevive.
- Troca de provedor só reinstancia o objeto se o enum mudou
  ([RepenteClient.cpp:91-97](../Source/RepentePd/Bridge/RepenteClient.cpp#L91-L97)).

---

## 3. CAMPOS DESCARTADOS DA RESPOSTA

A resposta HTTP atravessa três camadas, e **cada uma estreita o tipo**: corpo HTTP completo
→ `std::string` → `juce::String` de texto puro. Nada além do texto e do tempo decorrido
chega ao `Bridge`.

### 3.1 Camada de transporte — `httpRequest`

[RepenteClient.cpp:40-74](../Source/RepentePd/Bridge/RepenteClient.cpp#L40-L74)

- Retorna **apenas** `stream->readEntireStreamAsString()`
  ([:73](../Source/RepentePd/Bridge/RepenteClient.cpp#L73)).
- **Perdido aqui: todos os headers de resposta.** `juce::URL::createInputStream` com
  `InputStreamOptions` recebe `withStatusCode(&statusOut)` mas nenhum ponteiro para os
  response headers ([:54-58](../Source/RepentePd/Bridge/RepenteClient.cpp#L54-L58)). Isso
  elimina `request-id`, `anthropic-ratelimit-*`, `x-ratelimit-*`, `retry-after` — dados que
  um harness de avaliação normalmente quer registrar.
- O `statusOut` é usado só para ramificar em
  [RepenteClient.cpp:194-204](../Source/RepentePd/Bridge/RepenteClient.cpp#L194-L204) e
  depois é descartado: num 200 o código nunca aparece na saída.

### 3.2 Parsing OpenAI — `OpenAIProvider::parseResponse`

[OpenAIProvider.cpp:42-65](../Source/RepentePd/Bridge/OpenAIProvider.cpp#L42-L65). Retorna
exclusivamente `choices[0].message.content`
([:64](../Source/RepentePd/Bridge/OpenAIProvider.cpp#L64)).

Perdidos nesta função:

| Campo | Nota |
|---|---|
| `id`, `object`, `created`, `model`, `system_fingerprint` | nunca lidos |
| `choices[0].finish_reason` | **nunca lido** — não há como distinguir `stop` de `length` |
| `choices[0].index`, `choices[0].logprobs` | nunca lidos |
| `choices[1..n]` | apenas o índice 0 é consultado ([:60](../Source/RepentePd/Bridge/OpenAIProvider.cpp#L60)) |
| `usage.prompt_tokens`, `usage.completion_tokens`, `usage.total_tokens` | **nunca lidos** |
| `message.role`, `message.tool_calls`, `message.refusal` | nunca lidos |

Consequência prática: quando o modelo trunca por `max_tokens`, o app só descobre
heuristicamente — `PdParser` classifica como `NoPatchReason::PatchFragment` se vir
`#X obj`/`#X connect`/`#X msg` sem cabeçalho `#N canvas`
([PdParser.cpp:145-147](../Source/RepentePd/Bridge/PdParser.cpp#L145-L147)) e sugere
aumentar `max_tokens` ([Bridge.cpp:207-208](../Source/RepentePd/Bridge/Bridge.cpp#L207-L208)).
Uma truncagem que caia exatamente no fim de um record fica indistinguível de uma resposta
completa. **O harness deve capturar `finish_reason` diretamente e não depender dessa
heurística.**

### 3.3 Parsing Anthropic — `AnthropicProvider::parseResponse`

[AnthropicProvider.cpp:79-111](../Source/RepentePd/Bridge/AnthropicProvider.cpp#L79-L111).
Concatena o campo `text` de todos os blocos com `type == "text"`
([:102-107](../Source/RepentePd/Bridge/AnthropicProvider.cpp#L102-L107)).

Perdidos nesta função:

| Campo | Nota |
|---|---|
| `id`, `model`, `role`, `type` | nunca lidos |
| `stop_reason` | **nunca lido** — mesmo problema de truncagem acima |
| `stop_sequence` | nunca lido |
| `usage.input_tokens`, `usage.output_tokens` | **nunca lidos** |
| `usage.cache_creation_input_tokens`, `usage.cache_read_input_tokens` | **nunca lidos** — a eficácia do `cache_control` de §2.3 é inobservável pelo app |
| blocos não-`text` (`thinking`, `tool_use`, `redacted_thinking`) | silenciosamente descartados pelo filtro em [:103-104](../Source/RepentePd/Bridge/AnthropicProvider.cpp#L103-L104) |

### 3.4 O que sobrevive até `Bridge::send`

O callback em [Bridge.cpp:108](../Source/RepentePd/Bridge/Bridge.cpp#L108) recebe um único
`juce::String const& response`. Além dele, só existe:

- `elapsedMs`, medido no `Bridge` em torno de `client.send()`
  ([Bridge.cpp:106](../Source/RepentePd/Bridge/Bridge.cpp#L106) e
  [:111](../Source/RepentePd/Bridge/Bridge.cpp#L111)) — inclui a construção do body, que é
  síncrona e desprezível.
- a convenção de que uma string começando com `"error:"` é falha
  ([Bridge.cpp:118](../Source/RepentePd/Bridge/Bridge.cpp#L118)); mensagens de erro são
  fabricadas em [RepenteClient.cpp:76-82](../Source/RepentePd/Bridge/RepenteClient.cpp#L76-L82)
  e nos dois `parseResponse`.

E há **mais uma perda a jusante**: o que vai para o histórico é `parsed.content`
([Bridge.cpp:141](../Source/RepentePd/Bridge/Bridge.cpp#L141)), isto é, texto já processado
por `PdParser::stripFences` ([PdParser.cpp:25-36](../Source/RepentePd/Bridge/PdParser.cpp#L25-L36))
e `extractPatch` ([PdParser.cpp:64-111](../Source/RepentePd/Bridge/PdParser.cpp#L64-L111)),
com o número de linhas descartadas reportado apenas no console
([Bridge.cpp:160-163](../Source/RepentePd/Bridge/Bridge.cpp#L160-L163)) e não guardado em
lugar nenhum. Nem mesmo o `VerboseLog` tem a resposta crua: ele recebe a string já parseada
pelo provider ([Bridge.cpp:116](../Source/RepentePd/Bridge/Bridge.cpp#L116)).

**Conclusão para o harness:** nenhuma métrica de token, custo, cache-hit ou motivo de parada
pode ser recuperada a partir do app. O harness precisa fazer as chamadas HTTP ele mesmo e
guardar o JSON de resposta completo — o app não é instrumentável para isso sem alteração de
código.

---

## 4. FLAGS PERSISTIDAS QUE ALTERAM COMPORTAMENTO

Defaults declarados em [SettingsFile.h:185-197](../Source/Utility/SettingsFile.h#L185-L197);
carregados na config do `Bridge` em
[PluginEditor.cpp:292-307](../Source/PluginEditor.cpp#L292-L307).

| Chave | Default | Efeito |
|---|---|---|
| `repente_url` | `http://localhost:11434` ([:185](../Source/Utility/SettingsFile.h#L185)) | Base da URL; combinada com o endpoint do provider em [RepenteClient.cpp:167](../Source/RepentePd/Bridge/RepenteClient.cpp#L167). |
| `repente_model` | `llama3.2` ([:186](../Source/Utility/SettingsFile.h#L186)) | Campo `model` do body; também vira o prefixo das linhas de console ([Bridge.cpp:26-30](../Source/RepentePd/Bridge/Bridge.cpp#L26-L30)). |
| `repente_provider` | `openai` ([:188](../Source/Utility/SettingsFile.h#L188)) | Escolhe `OpenAIProvider` vs `AnthropicProvider` — muda endpoint, headers e shape do body (§2). |
| `repente_max_tokens` | `4096` ([:189](../Source/Utility/SettingsFile.h#L189)) | Vai para `max_tokens`; `<= 0` faz o campo ser omitido no OpenAI e virar 4096 no Anthropic. |
| `repente_timeout_sec` | **ausente do mapa de defaults** (ver nota abaixo) | Teto da requisição inteira em segundos; lido só se presente ([PluginEditor.cpp:297](../Source/PluginEditor.cpp#L297)), senão vale o 120 do construtor ([RepenteClient.h:28](../Source/RepentePd/Bridge/RepenteClient.h#L28)). |
| `repente_openai_key` | `""` ([:190](../Source/Utility/SettingsFile.h#L190)) | Vira `Authorization: Bearer`; vazia ⇒ header omitido. |
| `repente_anthropic_key` | `""` ([:191](../Source/Utility/SettingsFile.h#L191)) | Vira `x-api-key`; vazia ⇒ header omitido. |
| `repente_key` | `""` ([:187](../Source/Utility/SettingsFile.h#L187)) | Depreciada. Migrada uma vez para `repente_openai_key` e limpa ([PluginEditor.cpp:299-307](../Source/PluginEditor.cpp#L299-L307)). |
| `repente_rewrite` | `true` ([:197](../Source/Utility/SettingsFile.h#L197)) | Liga/desliga o `PromptNormalizer` — **altera o texto do prompt enviado** ([Bridge.cpp:64-65](../Source/RepentePd/Bridge/Bridge.cpp#L64-L65)). |
| `repente_persist_history` | `false` ([:193](../Source/Utility/SettingsFile.h#L193)) | Se ligada, o histórico sobrevive ao restart e é replicado em requisições futuras ([Bridge.cpp:228-243](../Source/RepentePd/Bridge/Bridge.cpp#L228-L243)). |
| `repente_history` | `""` ([:194](../Source/Utility/SettingsFile.h#L194)) | O histórico serializado em si — conteúdo que **entra** no `messages[]` do próximo request. |
| `repente_verbose` | `false` ([:196](../Source/Utility/SettingsFile.h#L196)) | Só observabilidade: grava o turno no `VerboseLog` e emite o dump curl ([Bridge.cpp:84-101](../Source/RepentePd/Bridge/Bridge.cpp#L84-L101)). Não altera o request. |
| `repente_merge_mode` | `false` ([:192](../Source/Utility/SettingsFile.h#L192)) | Tratamento da resposta: `PD_PATCH` é mesclado no canvas atual em vez de abrir aba nova ([Bridge.cpp:164-171](../Source/RepentePd/Bridge/Bridge.cpp#L164-L171)). |
| `repente_autoplace` | `true` ([:195](../Source/Utility/SettingsFile.h#L195)) | Tratamento da resposta: descarta as coordenadas do LLM e reposiciona via `ObjectGrid` ([PatchMerger.cpp:39](../Source/RepentePd/Bridge/PatchMerger.cpp#L39), [Executor.cpp:141](../Source/RepentePd/Core/Executor.cpp#L141)). |

Resumindo o corte que importa para o harness: **alteram o que é enviado** — `url`, `model`,
`provider`, `max_tokens`, `timeout_sec`, as duas chaves de API, `rewrite`,
`persist_history` + `history`. **Alteram só o pós-processamento** — `merge_mode`,
`autoplace`, `verbose`.

Também relevante: presets sobrescrevem `url`/`provider`/`model`/`max_tokens` (e
`timeout_sec` se `> 0`) de uma vez
([PromptInput.cpp:626-631](../Source/RepentePd/UI/PromptInput.cpp#L626-L631)); o conjunto
embutido está em
[PresetLoader.cpp:15-79](../Source/RepentePd/Bridge/PresetLoader.cpp#L15-L79) e pode ser
sobreposto por `<appDataDir>/repente_presets.json`
([PresetLoader.cpp:81-84](../Source/RepentePd/Bridge/PresetLoader.cpp#L81-L84),
merge em [:139-147](../Source/RepentePd/Bridge/PresetLoader.cpp#L139-L147)).

### Nota — `repente_timeout_sec` não está no mapa de defaults

`/config timeout <n>` faz `setProperty("repente_timeout_sec", n)` seguido de `saveSettings()`
([PromptInput.cpp:579-580](../Source/RepentePd/UI/PromptInput.cpp#L579-L580)). `setProperty`
insere a chave em `settings` ([SettingsFile.cpp:758-762](../Source/Utility/SettingsFile.cpp#L758-L762)),
e `saveSettings()` itera `settings` chamando `defaultSettings.at(name)`
([SettingsFile.cpp:680](../Source/Utility/SettingsFile.cpp#L680) e
[:737](../Source/Utility/SettingsFile.cpp#L737)) sem testar existência. `defaultSettings` é
um `ankerl::unordered_dense::map` cujo `at()` chama `on_error_key_not_found()`, que lança
`std::out_of_range` ([UnorderedMap.h:133-136](../Source/Utility/UnorderedMap.h#L133-L136),
[:1296-1303](../Source/Utility/UnorderedMap.h#L1296-L1303)). A chave não consta da lista em
[SettingsFile.h:185-197](../Source/Utility/SettingsFile.h#L185-L197) — todas as outras
`repente_*` constam. O próprio projeto registra essa armadilha como decisão explícita:
"SettingsFile custom keys must be in defaultSettings map — saveSettings() uses .at(name) —
throws out_of_range for unknown keys"
([.paul/PROJECT.md](../apps/pd-repente/.paul/PROJECT.md), decisão 03-03).

**INCERTO:** o efeito observável. A leitura estática indica exceção não capturada na
primeira chamada a `saveSettings()` após `/config timeout`, mas não executei o app para
confirmar se algo mais acima na pilha captura, nem se `/config preset <nome>` com
`timeout_sec > 0` ([PromptInput.cpp:630-631](../Source/RepentePd/UI/PromptInput.cpp#L630-L631))
dispara o mesmo caminho. Verificar rodando `/config timeout 300` no app antes de assumir que
essa flag é utilizável. Para o harness isso é secundário — importa apenas saber que **o
default efetivo do timeout é 120 s**, vindo do construtor e não do `SettingsFile`.

---

## 5. VERBOSELOG

Arquivo único: [VerboseLog.h](../Source/RepentePd/Bridge/VerboseLog.h) (header-only, sem `.cpp`).

### 5.1 Campos por turno

`struct VerboseTurn` — [VerboseLog.h:13-17](../Source/RepentePd/Bridge/VerboseLog.h#L13-L17):

| Campo | Tipo | Conteúdo |
|---|---|---|
| `request` | `juce::String` | duas partes concatenadas, ver abaixo |
| `response` | `juce::String` | texto **já parseado** pelo provider (não o JSON cru) — [Bridge.cpp:116](../Source/RepentePd/Bridge/Bridge.cpp#L116) |
| `elapsedMs` | `double` | round-trip medido no `Bridge` — [Bridge.cpp:111](../Source/RepentePd/Bridge/Bridge.cpp#L111) |

Mais o `id` inteiro, chave do `deque` ([:73](../Source/RepentePd/Bridge/VerboseLog.h#L73)).

O campo `request` é montado em dois momentos:

1. `VerboseLog::record(newTurnDump)` — [Bridge.cpp:90](../Source/RepentePd/Bridge/Bridge.cpp#L90).
   `newTurnDump` ([Bridge.cpp:69-72](../Source/RepentePd/Bridge/Bridge.cpp#L69-L72)) é
   `"[system]\n<contexto>\n\n[user]\n<wrappedPrompt>"` — **sem o histórico**, deliberadamente.
2. `VerboseLog::appendRequestDetail(id, dump)` — [Bridge.cpp:98-100](../Source/RepentePd/Bridge/Bridge.cpp#L98-L100)
   → [VerboseLog.h:49-57](../Source/RepentePd/Bridge/VerboseLog.h#L49-L57), que anexa
   `"\n\n" + dump`. O `dump` é o comando curl construído em
   [RepenteClient.cpp:173-183](../Source/RepentePd/Bridge/RepenteClient.cpp#L173-L183):
   `curl -X POST '<url>' \` + um `-H` por header + `-d '<body JSON completo>'`. **Este sim
   contém o histórico inteiro**, por ser o body literal. `Authorization` e `x-api-key` saem
   como `***REDACTED***` ([RepenteClient.cpp:176-179](../Source/RepentePd/Bridge/RepenteClient.cpp#L176-L179)).
   Construído de forma síncrona antes da thread de rede, portanto sempre presente.

Gravação só acontece se `repente_verbose` estiver ligada **ou** se `analyzeOnly` for true
([Bridge.cpp:89](../Source/RepentePd/Bridge/Bridge.cpp#L89)) — logo `/analyze` e `/listen`
sem prompt são sempre registrados.

### 5.2 Persistência

**Não persiste.** O registro é `static inline std::deque<std::pair<int, VerboseTurn>> turns`
([VerboseLog.h:73](../Source/RepentePd/Bridge/VerboseLog.h#L73)), memória do processo, com
teto de 200 turnos ([:71](../Source/RepentePd/Bridge/VerboseLog.h#L71)) e descarte pela
frente ([:31-32](../Source/RepentePd/Bridge/VerboseLog.h#L31-L32)). Nada é escrito em disco:
não há `File`, `FileOutputStream` nem `SettingsFile` em `VerboseLog.h`. Tudo se perde ao
fechar o app.

### 5.3 Caminho de exportação

**Não existe.** O único consumidor de `VerboseLog::find` no repositório é o menu de contexto
do console: [Console.h:200-216](../Source/Sidebar/Console.h#L200-L216) extrai o `[#N]` do fim
da linha, faz `find`, e mostra o texto num `TextEditor` read-only dentro de um callout
([:205-215](../Source/Sidebar/Console.h#L205-L215)). Não há botão de salvar, nem "copiar
tudo", nem serialização. O usuário pode selecionar o texto no `TextEditor` manualmente,
um turno por vez.

### 5.4 O que seria preciso para exportar JSONL sem alterar comportamento existente

Nenhuma mudança de comportamento é necessária — o dado já está todo em memória; falta
apenas um leitor. O caminho mínimo, puramente aditivo:

1. Em `VerboseLog`, um método `static std::vector<std::pair<int, VerboseTurn>> snapshot()`
   (ou um `forEach`) devolvendo cópia do `deque`. `find` já é read-only
   ([:59-68](../Source/RepentePd/Bridge/VerboseLog.h#L59-L68)); um snapshot segue o mesmo
   contrato e não toca em nada existente.
2. Um serializador para JSONL — uma linha por turno com `{id, request, response,
   elapsed_ms}` — via `juce::JSON`/`DynamicObject`, do mesmo modo que
   `Bridge::serializeHistory` ([Bridge.cpp:245-255](../Source/RepentePd/Bridge/Bridge.cpp#L245-L255))
   já faz para o histórico.
3. Um gatilho novo, p.ex. `/config verbose export <caminho>`, adicionado ao bloco de
   comandos de `/config` ao lado de `verbose on|off`
   ([PromptInput.cpp:695-701](../Source/RepentePd/UI/PromptInput.cpp#L695-L701)).

Duas limitações permanecem, e nenhuma delas se resolve por exportação:

- `response` continua sendo o texto pós-provider; `finish_reason`/`usage` **não existem em
  memória** (§3). Um JSONL do `VerboseLog` não pode conter contagem de tokens.
- O turno só é registrado com `repente_verbose` ligada — cobertura parcial de uma sessão
  onde a flag foi ligada no meio.

Dado o §3, a recomendação é que o harness **não dependa do `VerboseLog`**: faça as
requisições HTTP diretamente em Python, reproduzindo o body conforme §1 e §2, e registre a
resposta crua completa. O `VerboseLog` serve bem como *oráculo de validação* — rodar o app
com `verbose on`, capturar o dump curl de um turno e conferir byte a byte contra o body que
o harness gera para os mesmos inputs.

---

## 6. UNIVERSO DE OBJETOS

Existem **duas** fontes independentes de nomes de objeto, com coberturas diferentes.

### 6.1 Fonte de runtime (autoritativa, exige pd rodando)

`pd::Library::updateLibrary()` —
[Library.cpp:66-127](../Source/Pd/Library.cpp#L66-L127). Monta `allObjects` a partir de:

1. **A tabela de métodos de `pd_objectmaker`** via `libpd_get_class_methods`
   ([Library.cpp:79-95](../Source/Pd/Library.cpp#L79-L95)) — ou seja, tudo que o pd
   consegue instanciar por nome naquele processo: vanilla + ELSE + Cyclone + Gem + tudo que
   os `*_setup()` registraram ([Setup.cpp:2407+](../Source/Pd/Setup.cpp#L2407)).
   **Filtro** ([Library.cpp:92](../Source/Pd/Library.cpp#L92)): descarta nomes que comecem
   com `else/` ou `cyclone/`, ou que terminem em `_aliased` ou `:gfx`.
2. **Abstrações `.pd` / `.pd_lua`** encontradas nos search paths declarados em `settings.json`
   ([Library.cpp:98-115](../Source/Pd/Library.cpp#L98-L115)), excluindo `help-*` e `*-help`.
   Os diretórios default estão em [Library.h:92-98](../Source/Pd/Library.h#L92-L98)
   (`Abstractions/else`, `Abstractions/cyclone`, `Abstractions/heavylib`, `Externals`,
   `Extra/else`, `Extra`).
3. **Cinco nomes hardcoded**: `graph`, `garray`
   ([Library.cpp:118-119](../Source/Pd/Library.cpp#L118-L119)) e `float`, `symbol`, `list`
   ([Library.cpp:122-124](../Source/Pd/Library.cpp#L122-L124)).

Exposto por `Library::getAllObjects()`
([Library.cpp:357-360](../Source/Pd/Library.cpp#L357-L360),
[Library.h:75](../Source/Pd/Library.h#L75)); o consumidor real é o browser de objetos
([ObjectBrowserDialog.h:727](../Source/Dialogs/ObjectBrowserDialog.h#L727)).

**Não é extraível em tempo de build** — depende de uma instância libpd viva e de
`settings.json`. Extrair exigiria rodar o app (o que, por §7, exige GUI).

**INCERTO:** se o filtro de `else/`/`cyclone/` em
[Library.cpp:92](../Source/Pd/Library.cpp#L92) remove objetos que **só** existem com prefixo,
ou se o `set_class_prefix(gensym("cyclone"))` em
[Instance.cpp:724](../Source/Pd/Instance.cpp#L724) garante que cada objeto também esteja
registrado sem prefixo. Se for o primeiro caso, `allObjects` subestima o universo real de
Cyclone. Não confirmei por leitura — exigiria inspecionar como o pd-else/pd-cyclone
registram as classes.

### 6.2 Fonte estática (extraível hoje, sem build)

`Resources/Documentation/<origem>/*.json` — um arquivo JSON por objeto. Contagem atual:

| Origem | Arquivos |
|---|---|
| `vanilla` | 294 |
| `ELSE` | 573 |
| `cyclone` | 223 |
| `Gem` | 529 |
| `heavylib` | 29 |
| `pdlua` | 2 |
| `plugdata` | 3 |

Schema relevante (exemplo em `Resources/Documentation/vanilla/abs.json`):

```json
{ "title": ["abs"], "description": "...", "origin": "vanilla", "categories": [...],
  "inlets": [...], "outlets": [...], "arguments": [...], "methods": [...], "flags": [...] }
```

`title` pode ser **string ou lista de strings** — o script de packaging trata os dois casos
([parse_documentation.py:21-25](../Resources/Scripts/parse_documentation.py#L21-L25)), e a
lista é o mecanismo de aliases (um JSON, vários nomes criáveis).

Esses JSONs são compactados em `Documentation.bin`
([parse_documentation.py:61-73](../Resources/Scripts/parse_documentation.py#L61-L73)),
embutidos como recurso binário e lidos em runtime por
[Library.cpp:131-168](../Source/Pd/Library.cpp#L131-L168). A lista canônica de origens está
em [Library.h:100](../Source/Pd/Library.h#L100):
`{"vanilla", "ELSE", "cyclone", "Gem", "heavylib", "pdlua"}`.

**Para um validador estático, esta é a fonte a usar.** É extraível para texto puro com um
script trivial em Python (`glob` sobre `Resources/Documentation/*/*.json`, ler `title` e
`origin`, achatar a lista) — sem compilar nada, sem rodar o app, e o diretório está
versionado no repo. Também dá metadados úteis de graça: número de inlets/outlets e
argumentos esperados, o que permite validar mais que o nome.

Ressalvas a documentar no validador:

- **Cobertura de documentação ≠ cobertura de `objectmaker`.** Objetos sem helpfile não têm
  JSON e seriam falsos negativos. A diferença entre as duas listas é mensurável rodando o
  app uma vez e comparando com `getAllObjects()`.
- Gem só é registrado se `ENABLE_GEM` estiver ligado
  ([Library.cpp:192-198](../Source/Pd/Library.cpp#L192-L198)); o build padrão tem
  `enable_gem` = `false` ([SettingsFile.h:167](../Source/Utility/SettingsFile.h#L167)).
  Um validador de patches gerados provavelmente deve **excluir** Gem.
- Objetos vanilla especiais (`graph`, `garray`, `float`, `symbol`, `list`) precisam ser
  adicionados à mão, como o próprio `Library` faz.
- Abstrações do submódulo `pd-else` são arquivos `.pd` em disco — também enumeráveis
  estaticamente por `glob`, se o submódulo estiver inicializado.

### 6.3 O que já existe de validação no repo

`PatchValidator::sanitizeConnections`
([PatchValidator.cpp:24-81](../Source/RepentePd/Bridge/PatchValidator.cpp#L24-L81), chamado
em [PluginProcessor.cpp:1573](../Source/PluginProcessor.cpp#L1573)) é validação
**estrutural**, não de nomes: rastreia índices de box por frame de canvas (com pilha para
subpatches) e remove linhas `#X connect` que referenciem um `#X array`, porque isso derruba
o libpd ([PluginProcessor.cpp:1563-1568](../Source/PluginProcessor.cpp#L1563-L1568)). Não
consulta lista de objetos nenhuma. É complementar ao validador de nomes que você quer
construir, não sobreposto. Quando remove alguma conexão, o patch é aberto a partir de uma
cópia temporária, mas com `glob_forcefilename` apontando para o nome e o diretório do arquivo
original — abstrações e caminhos de `[declare]` continuam resolvendo como antes — e a cópia é
apagada logo após a carga.

---

## 7. EXECUÇÃO HEADLESS

**Não, este repo não carrega um patch nem processa áudio sem GUI e sem device.** Detalhe do
que impede, em ordem de bloqueio:

### 7.1 Um único ponto de entrada, sem bifurcação headless

`PlugDataApp::initialise` — [PlugDataApp.h:107-150](../Source/Standalone/PlugDataApp.h#L107-L150).
Executa incondicionalmente, nesta ordem:

1. `SettingsFile::getInstance()->initialise()` ([:129](../Source/Standalone/PlugDataApp.h#L129));
2. `Desktop::getInstance().getDisplays().getPrimaryDisplay()->userArea`
   ([:131](../Source/Standalone/PlugDataApp.h#L131)) — **desreferencia o display primário**,
   exigindo um servidor gráfico;
3. `std::make_unique<StandalonePluginHolder>()` ([:135](../Source/Standalone/PlugDataApp.h#L135)),
   cujo construtor chama `createPlugin()` e agenda `setupAudioDevices(); startPlaying();`
   ([PlugDataWindow.h:55-69](../Source/Standalone/PlugDataWindow.h#L55-L69));
4. `new PlugDataWindow(processor->createEditorIfNeeded())`
   ([:141](../Source/Standalone/PlugDataApp.h#L141)) e `setVisible(true)`
   ([:144](../Source/Standalone/PlugDataApp.h#L144)).

Não há flag, variável de ambiente ou `#if` que pule esse caminho para carregar um patch.

### 7.2 O único bypass existente não serve

`PLUGDATA_CI_TESTS_ONLY=1` — [PlugDataApp.h:109-125](../Source/Standalone/PlugDataApp.h#L109-L125),
compilado só sob `ENABLE_TESTING`. Roda `UnitTestRunner::runTestsInCategory("RepentePd")` e
sai com `std::_Exit`. O comentário no próprio código diz o porquê
([:110-114](../Source/Standalone/PlugDataApp.h#L110-L114)): ele existe justamente para
**contornar** a construção do `StandalonePluginHolder`, que trava em containers headless.
Ou seja: bypassa a inicialização do pd inteira — não há instância, não há patch, não há
áudio. Serve para testes unitários puros e nada além disso.

E mesmo esse caminho precisa de display: o CI o roda sob `xvfb-run`
([pd-repente-ci.yml:52-53](../.github/workflows/pd-repente-ci.yml#L52-L53)).

### 7.3 Argumentos de linha de comando estão mortos

`parseSystemArguments` — [PlugDataApp.h:159-210](../Source/Standalone/PlugDataApp.h#L159-L210).
A chamada a `parse_startup_arguments` está **comentada**
([:173](../Source/Standalone/PlugDataApp.h#L173)):

```cpp
constexpr int retval = 0; // parse_startup_arguments(argv.data(), argc, &openlist, &messagelist);
```

Portanto `openlist` e `messagelist` são sempre `nullptr`, e os laços de `-open`
([:177-185](../Source/Standalone/PlugDataApp.h#L177-L185)) e `-send`
([:198-203](../Source/Standalone/PlugDataApp.h#L198-L203)) nunca executam. As flags de linha
de comando do Pd (`-nogui`, `-batch`, `-open`, `-send`) **não são suportadas**.

O que sobra é abrir patches por caminho nu em `argv`, só Linux/Windows
([:187-195](../Source/Standalone/PlugDataApp.h#L187-L195)) — e isso roda **depois** de
`mainWindow->setVisible(true)`, via `editor->getTabComponent().openPatch(...)`, ou seja
depende do editor existir.

### 7.4 Áudio exige device real

`deviceManager.initialise(inputChannels, outputChannels, savedState, true, "", nullptr)` —
[PlugDataWindow.h:190](../Source/Standalone/PlugDataWindow.h#L190). Nenhum device dummy nem
render offline é configurado em lugar nenhum. `processBlock` só é chamado pelo callback do
`AudioIODevice`, e é dele que dependem tanto o `AudioCapture` do `/listen` quanto o
`Recorder` ([PluginProcessor.cpp:917-920](../Source/PluginProcessor.cpp#L917-L920)) — que
além disso só liga via UI, `toggleRecording(editor)`
([PluginProcessor.cpp:1708](../Source/PluginProcessor.cpp#L1708)).

**INCERTO:** se `deviceManager.initialise(..., selectDefaultDeviceOnFailure=true, ...)` numa
máquina sem nenhum device de áudio falha graciosamente (permitindo que o resto do app suba
sem áudio) ou trava/aborta. O CI Linux roda o binário sob xvfb sem device de áudio
declarado, mas via `PLUGDATA_CI_TESTS_ONLY`, que nunca chega a essa linha — logo o CI não
prova nada sobre isso. Verificável rodando o standalone com `ENABLE_TESTING=OFF` num
container sem ALSA.

### 7.5 O que seria necessário

Para ter render offline no próprio repo faltam três coisas, nenhuma delas presente:

1. um parser de argumentos de verdade (o atual está comentado);
2. um caminho que instancie `PluginProcessor` e carregue um patch **sem** `PluginEditor` —
   hoje `loadPatch` ([PluginProcessor.cpp:1554](../Source/PluginProcessor.cpp#L1554)) em si
   não exige editor, mas nada o invoca fora do fluxo de UI;
3. um laço manual `prepareToPlay` + `processBlock` em blocos, ou um `AudioIODevice` dummy,
   escrevendo num `AudioFormatWriter` — em vez do callback de device.

**Recomendação para o harness (fora deste repo):** renderizar áudio com `pd -nogui -batch`
ou libpd diretamente em Python, já que o formato `.pd` produzido é padrão e independe do
plugdata. Isso exige carregar os externals ELSE/Cyclone no path do pd, senão patches que os
usem falham na instanciação — o que, aliás, é exatamente o tipo de erro que o validador
estático de §6 deve pegar antes de chegar ao render.

---

## Apêndice — checklist de reprodução para o harness

Para um turno único, canvas vazio, provider OpenAI-compatível:

1. `wrapped = normalize(prompt)` se `rewrite`, senão `prompt` (§1.4).
2. `messages = [{"role":"user","content":wrapped}]` — sem `system`, porque canvas vazio
   produz contexto vazio (§1.3a).
3. `POST <url>/v1/chat/completions`, headers `Content-Type`, `Accept` e `Authorization` se
   houver chave (§2.1).
4. Body `{"max_tokens":4096,"messages":[…],"model":<model>,"stream":false}` — **sem
   temperature** (§1.6).
5. Extrair `choices[0].message.content`; guardar `finish_reason` e `usage` **no harness**,
   já que o app os perde (§3).
6. Para multi-turno, o `assistant` replicado deve ser o texto pós-`stripFences`/`extractPatch`,
   e o `user` replicado deve ser o prompt **cru**, não o normalizado (§1.4, §1.5).
