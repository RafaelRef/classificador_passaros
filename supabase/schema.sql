-- Esquema do banco no Supabase.
--
-- Como rodar: no painel do Supabase, SQL Editor -> New query -> cola isto
-- inteiro -> Run. Pode rodar de novo sem medo; tudo aqui é idempotente.
--
-- Por que Supabase e não o disco do Render: no plano grátis do Render o
-- sistema de arquivos é apagado a cada publicação, reinício ou desligamento
-- por falta de uso, e o Postgres grátis deles expira em 30 dias. As fotos e o
-- histórico sumiriam sozinhos. O Postgres do Supabase não expira, e o Storage
-- guarda as fotos de verdade.

-- ---------------------------------------------------------------------------
-- A tabela
-- ---------------------------------------------------------------------------

create table if not exists public.sightings (
    id                      bigserial primary key,
    -- timestamptz e não texto: aqui o Postgres faz o fuso certo sozinho, e a
    -- versão SQLite do projeto guardava texto em UTC justamente porque o
    -- SQLite não tem esse tipo.
    seen_at                 timestamptz not null default now(),
    species_common_name     text        not null,
    species_scientific_name text,
    confidence              real        not null,
    -- "placa" (veio do ESP32 sozinho) ou "pc" (veio do pipeline do computador).
    source                  text        not null,
    -- Nome do objeto dentro do bucket de fotos, não um caminho de disco.
    image_path              text        not null,
    taxon_id                integer
);

-- O site quase sempre pergunta "o que apareceu entre tal e tal data", em ordem
-- de quando foi visto. Sem este índice, cada visita varre a tabela inteira.
create index if not exists sightings_seen_at_idx
    on public.sightings (seen_at desc);

-- Contagem por espécie é a outra pergunta frequente ("quantas vezes veio o
-- bem-te-vi?", "quantas espécies no total?").
create index if not exists sightings_especie_idx
    on public.sightings (species_common_name);

-- ---------------------------------------------------------------------------
-- Quem pode fazer o quê
-- ---------------------------------------------------------------------------

alter table public.sightings enable row level security;

-- A placa grava com a chave anônima, que fica embutida no firmware. Firmware
-- se lê com uma gravadora na mão, então essa chave tem que valer SÓ pra
-- inserir: quem a extrair da placa consegue cadastrar um avistamento falso, e
-- nada além disso — não lê o histórico, não apaga, não altera.
drop policy if exists "placa so insere" on public.sightings;
create policy "placa so insere"
    on public.sightings for insert
    to anon
    with check (true);

-- O site lê com a chave de serviço, do lado do servidor, onde o visitante
-- nunca a vê. Por isso o anônimo não precisa (e não deve) ter permissão de
-- leitura direta na tabela.

-- ---------------------------------------------------------------------------
-- O bucket das fotos
-- ---------------------------------------------------------------------------

-- Público pra leitura porque o próprio site vai ser público — o link vai na
-- descrição do grupo do Telegram — e assim a foto carrega direto no <img>, sem
-- o site ter que intermediar cada imagem. Quem souber o nome exato do arquivo
-- vê a foto; não dá pra listar o bucket.
insert into storage.buckets (id, name, public)
values ('fotos', 'fotos', true)
on conflict (id) do update set public = true;

-- Mesma lógica da tabela: a placa só envia, nunca apaga nem sobrescreve.
drop policy if exists "placa so envia foto" on storage.objects;
create policy "placa so envia foto"
    on storage.objects for insert
    to anon
    with check (bucket_id = 'fotos');
