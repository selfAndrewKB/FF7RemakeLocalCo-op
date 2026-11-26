"""Writes src/world/story_talk_table.h: the talks the story plays once, from the game's own field tables. Read-only on the
game's files.

  python -I story_talks.py <Field_dir> <out.h>

<Field_dir> holds the extracted End/Content/GameContents/DataObject/Field/<area>/ tables (.uasset + .uexp, decoded by
dataobject.py). A talk target is an ObjectActor, ObjectLayout, ObjectParty or ObjectEnemy whose talk attribute (index 5 of
its AttributeList; also the states trigger rows force onto its 'TargetIcon' attribute) reaches a state with a Status: the
trigger a press sends. The state that trigger leads to (its NextStateChange at the trigger's index) is the talk.

A story talk (research/RE-story-talks.md, section 4):
  - one-shot: the next state has no Status (the prompt goes); through the triggers its own acts send (three steps at
    most) it comes back to no state with the same Status; and not every answer comes back: when the triggers its
    planner events' lines also send (command 25: a Yes or a No) all lead back to the talk within three steps, as at an
    inn, the talk repeats (an answer that goes on, as a story talk's Yes, keeps it a story talk);
  - and its acts (act groups expanded) set a story flag, play a cutscene (act type 0), send an end trigger a state outside
    the object's talk states waits on, send or press a trigger that forces another object's state, or stage Cloud (a
    planner event's command 5, 2, 8 or 38 on Cloud, through NextPE and branch rows, or an act 4, 0x58 or 0x64 naming Cloud).
A planner event alone does not make one: repeatable chatter plays planner events too.
"""
import collections, pathlib, sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import dataobject  # noqa: E402

CLOUD = {'Cloud', 'LEADER', 'Leader'}
TALK_TABLES = ('ObjectActor', 'ObjectLayout', 'ObjectParty', 'ObjectEnemy')
OWNER_TABLES = TALK_TABLES + ('Object', 'ObjectTreasure', 'ObjectBattleScene', 'ObjectEnvironmentSet', 'ObjectPlannerLevelSet')
TALK_ATTRIBUTE = 5
TRIGGERS_READ = 8  # the state manager reads a state's first eight triggers
RETURN_STEPS = 3
PLAN_EVENT_TYPES = (1, 16)
CUTSCENE_TYPE = 0
STAGING_ACT_TYPES = (4, 0x58, 0x64)
STAGING_COMMANDS = (2, 5, 8)
STAGING_ANY_ARG_COMMAND = 38
SEND_TRIGGER_COMMAND = 25
COMMAND_ARGS = 8


def table(area_dir, name):
    path = area_dir / f'{name}.uasset'
    return dataobject.load(path)[1] if path.exists() else []


def story_talks(area_dir):
    sc = {r['Name']: r for r in table(area_dir, 'StateChange')}
    trg = {r['Name']: r for r in table(area_dir, 'StateTrigger')}
    act = {r['Name']: r for r in table(area_dir, 'Action')}
    acg = {r['Name']: r['ActionGroupLIst_Array'] for r in table(area_dir, 'ActionGroup')}
    pe = {r['Name']: r for r in table(area_dir, 'PlannerEvent')}

    def steps(state):
        """A state's triggers as the state manager reads them (the first eight, up to the first empty one), each with the
        next state at its index ('' when the next list is shorter)."""
        out = []
        nexts = state['NextStateChange_Array']
        for i, t in enumerate(state['StateTriggerList_Array'][:TRIGGERS_READ]):
            if not t or t == 'None':
                break
            out.append((t, nexts[i] if i < len(nexts) else ''))
        return out

    waiters = collections.defaultdict(set)
    for s in sc.values():
        for t, _ in steps(s):
            waiters[t].add(s['Name'])
    forced = collections.defaultdict(list)
    for r in trg.values():
        for o, a, s in zip(r['ObjectIDList_Array'], r['AttributeNameList_Array'], r['StateChangeIDList_Array']):
            forced[o].append((a, s))

    def walk(starts):
        seen, todo = set(), [s for s in starts if s]
        while todo:
            s = todo.pop()
            if s in seen or s not in sc:
                continue
            seen.add(s)
            todo += sc[s]['NextStateChange_Array'] + sc[s]['SwapStateChange_Array']
        return seen

    owner = collections.defaultdict(set)
    objects = []
    for t in OWNER_TABLES:
        for r in table(area_dir, t):
            starts = list(r.get('AttributeList_Array') or []) + [r.get('StartStateChange') or '']
            starts += [s for _, s in forced.get(r['Name'], [])]
            for s in walk(starts):
                owner[s].add(r['Name'])
            if t in TALK_TABLES:
                objects.append(r)

    def expand(names):
        out = []
        for n in names:
            if n in acg:
                out += [a for a in acg[n] if a]
            elif n:
                out.append(n)
        return out

    def pe_rows(root):
        rows, todo, seen = [], [root], set()
        while todo:
            n = todo.pop()
            if n in seen or n not in pe:
                continue
            seen.add(n)
            rows.append(pe[n])
            if pe[n]['NextPE']:
                todo.append(pe[n]['NextPE'])
            todo += [a for a in pe[n]['CommandArgumentList_Array'] if a in pe]
        return rows

    def lines_send(arows):
        """The triggers the planner events of these acts send from their lines (command 25)."""
        sent = set()
        for a in arows:
            if a['Type'] in PLAN_EVENT_TYPES and a['StringArgumentList_Array']:
                for r in pe_rows(a['StringArgumentList_Array'][0]):
                    args = r['CommandArgumentList_Array']
                    for i, c in enumerate(r['CommandTypeList_Array']):
                        if c == SEND_TRIGGER_COMMAND:
                            sent |= set(x for x in args[COMMAND_ARGS * i:COMMAND_ARGS * i + COMMAND_ARGS] if x in waiters or x in trg)
        return sent

    def act_sends(state):
        return set(t for a in expand(state['EnterActionList_Array']) if a in act for t in act[a]['EndStateTriggerList_Array'] if t)

    def sends_of(state):
        return act_sends(state) | lines_send([act[a] for a in expand(state['EnterActionList_Array']) if a in act])

    def stages_cloud_in(rows):
        for r in rows:
            args = r['CommandArgumentList_Array']
            for i, c in enumerate(r['CommandTypeList_Array']):
                a = args[COMMAND_ARGS * i:COMMAND_ARGS * i + COMMAND_ARGS] + [''] * COMMAND_ARGS
                if (c in STAGING_COMMANDS and a[1] in CLOUD) or (c == STAGING_ANY_ARG_COMMAND and any(x in CLOUD for x in a)):
                    return True
        return False

    def every_answer_returns(m, status, sent, depth):
        """Every branch the talk can take from `m`, on the triggers its acts and lines send, comes back to a state with the
        talk's Status within `depth` steps; a sent trigger whose next state is missing is an answer that goes on."""
        if m['Status'] == status:
            return True
        mine = sends_of(m) | sent
        branches = [nn for t, nn in steps(m) if t in mine]
        return depth > 0 and bool(branches) and all(nn in sc and every_answer_returns(sc[nn], status, mine, depth - 1)
                                                    for nn in branches)

    found = set()
    for r in objects:
        attrs = r.get('AttributeList_Array') or []
        start = attrs[TALK_ATTRIBUTE] if len(attrs) > TALK_ATTRIBUTE else ''
        graph = walk([start] + [s for a, s in forced.get(r['Name'], []) if a == 'TargetIcon'])
        for name in sorted(graph):
            s = sc[name]
            status = s['Status']
            if not status or status in ('None', 'MoveToTarget'):
                continue
            nxt = next((nn for t, nn in steps(s) if t == status), '')
            n = sc.get(nxt)
            if n is None or n['Status']:
                continue
            arows = [act[a] for a in expand(n['EnterActionList_Array']) if a in act]
            sends = set(t for a in arows for t in a['EndStateTriggerList_Array'] if t)
            repeat, frontier, seen = False, [n], {nxt}
            for _ in range(RETURN_STEPS):
                step = []
                for m in frontier:
                    msends = act_sends(m) | sends
                    for t, nn in steps(m):
                        if t in msends and nn in sc and nn not in seen:
                            seen.add(nn)
                            repeat = repeat or sc[nn]['Status'] == status
                            step.append(sc[nn])
                frontier = step
            if repeat or every_answer_returns(n, status, sends, RETURN_STEPS):
                continue
            flags = any(f for a in arows for f in a['EndStoryFlag_Array'] + a['StartStoryFlag_Array'])
            cutscene = any(a['Type'] == CUTSCENE_TYPE for a in arows)
            waited = any(owner.get(w, set()) - {r['Name']} or w not in graph for t in sends for w in waiters.get(t, ()))
            forcing = any(t in trg and any(o != r['Name'] for o in trg[t]['ObjectIDList_Array']) for t in sends | {status})
            staged = any(a['Type'] in STAGING_ACT_TYPES and any(x in CLOUD or x.endswith('_Cloud') for x in a['StringArgumentList_Array'])
                         for a in arows)
            staged = staged or any(a['Type'] in PLAN_EVENT_TYPES and a['StringArgumentList_Array'] and
                                   stages_cloud_in(pe_rows(a['StringArgumentList_Array'][0])) for a in arows)
            if flags or cutscene or waited or forcing or staged:
                found.add((r['Name'], name))
    return found


def main():
    field, out = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
    entries = []
    for area_dir in sorted(p for p in field.iterdir() if p.is_dir()):
        entries += [(area_dir.name, o, s) for o, s in sorted(story_talks(area_dir))]
    lines = [
        '#pragma once',
        '',
        '// Generated by tools/story_talks.py from the game\'s field tables; do not edit. Each entry is a talk target and the',
        '// talk state whose press starts a talk the story plays once (the rules: the generator\'s own description).',
        '',
        'namespace lss::world::story_talk_table {',
        '',
        'struct Entry',
        '{',
        '    const wchar_t* object;',
        '    const wchar_t* state;',
        '};',
        '',
        'inline constexpr Entry kEntries[] = {',
    ]
    area = None
    for a, o, s in entries:
        if a != area:
            lines.append(f'    // {a}')
            area = a
        lines.append(f'    {{L"{o}", L"{s}"}},')
    lines += ['};', '', '}  // namespace lss::world::story_talk_table', '']
    out.write_text('\n'.join(lines), encoding='utf-8', newline='\n')
    print(f'{len(entries)} story talks in {len(set(a for a, _, _ in entries))} areas -> {out}')


if __name__ == '__main__':
    main()
