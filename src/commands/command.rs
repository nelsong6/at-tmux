//! command: prompt, confirm, list, history, clear-history (cmd-command-prompt.c,
//! cmd-confirm-before.c, cmd-show-prompt-history.c, list-commands in cmd-list-keys.c).
//!
//! `command prompt` is a person's: its template is text a person typed, the answers put in
//! for `%%` or `%1` (command::template_replace) and the result read as their command line.
//! A built-in never asks this way (it uses ui::prompt with compiled answer code).
//! `command confirm` runs a typed action, never text.
//!
//! Stated differences from the C (nothing reads them):
//! - confirm's default prompt names the command as the world types it (`Confirm 'pane
//!   kill'?`), or a handler by its name; the C named its old command (`kill-pane`).
//! - With no -p, prompt shows the template's command as the world names it.

use super::outside::{self, PromptFlags, PromptNext, Run};
use crate::command::queue::Item;
use crate::command::{CmdResult, CommandEntry, Found, TargetKind};
use crate::ids::ClientId;
use crate::keys::bindings::Action;
use crate::Core;
use at_language::request::Request;

/// One prompt of several (struct cmd_command_prompt_prompt).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Prompt {
    pub prompt: String,
    pub input: String,
}

/// The prompts -p and -I give: split at commas, each prompt followed by a space unless it is
/// the default `:`; with -l one prompt and one input, as given.
pub fn prompts(r: &at_language::CommandPrompt) -> Vec<Prompt> {
    let (text, space) = match (&r.prompts, &r.template) {
        (Some(p), _) => (p.clone(), true),
        (None, Some(t)) => (format!("({})", template_command(t)), true),
        (None, None) => (":".to_string(), false),
    };
    if r.literal_inputs {
        return vec![Prompt {
            prompt: text,
            input: r.inputs.clone().unwrap_or_default(),
        }];
    }
    let mut inputs = r.inputs.as_deref().map(|i| i.split(','));
    text.split(',')
        .map(|p| Prompt {
            prompt: if space {
                format!("{p} ")
            } else {
                p.to_string()
            },
            input: inputs
                .as_mut()
                .and_then(|i| i.next())
                .unwrap_or("")
                .to_string(),
        })
        .collect()
}

/// The command a template runs, as the world names it (args_make_commands_get_command): its
/// first words' command, else its first word.
pub fn template_command(template: &str) -> String {
    let words = at_language::words::split(template).unwrap_or_default();
    match outside::find_words(&words) {
        Ok((command, _)) => command.name.to_string(),
        Err(_) => words.first().cloned().unwrap_or_default(),
    }
}

/// args_make_commands: the template with each answer put in (`%1` the first, and `%%` the
/// first unnumbered), read as a command line; with no template the answer is the line.
pub fn make_commands(template: Option<&str>, answers: &[String]) -> Result<Vec<Action>, String> {
    let mut line = template.unwrap_or("%1").to_string();
    for (i, answer) in answers.iter().enumerate() {
        line = crate::command::template_replace(&line, answer, i as u32 + 1);
    }
    outside::parse_line(&line).map(|requests| requests.into_iter().map(Action::Request).collect())
}

/// The prompt's flags from -1, -N, -i, -k and -e, the first given winning.
pub fn prompt_flags(r: &at_language::CommandPrompt) -> PromptFlags {
    let mut f = PromptFlags::default();
    if r.one_key {
        f.single = true;
    } else if r.numeric {
        f.numeric = true;
    } else if r.incremental {
        f.incremental = true;
    } else if r.key_name {
        f.key = true;
    } else if r.on_change {
        f.bspace_exit = true;
    }
    f
}

/// What a prompt keeps while it is open (struct cmd_command_prompt_cdata).
struct Asking {
    /// The item waiting for the answers, unless -b or -i.
    item: Option<u64>,
    template: Option<String>,
    expand: bool,
    target: Found,
    origin: crate::command::queue::Origin,
    flags: PromptFlags,
    prompts: Vec<Prompt>,
    current: usize,
    answers: Vec<String>,
}

impl Asking {
    /// cmd_command_prompt_callback.
    fn input(
        &mut self,
        core: &mut Core,
        client: ClientId,
        s: Option<&str>,
        done: bool,
    ) -> PromptNext {
        let Some(s) = s else {
            return self.close(core);
        };
        if done {
            if self.flags.incremental {
                return self.close(core);
            }
            self.answers.push(s.to_string());
            self.current += 1;
            if let Some(next) = self.prompts.get(self.current) {
                return PromptNext::Update {
                    prompt: next.prompt.clone(),
                    input: next.input.clone(),
                };
            }
        }
        let mut answers = self.answers.clone();
        if !done {
            answers.push(s.to_string());
        }
        let template = match (&self.template, self.expand) {
            (Some(t), true) => {
                let ctx = crate::format::Context {
                    client: Some(client),
                    session: self.target.session,
                    tab: self.target.tab,
                    pane: self.target.pane,
                };
                Some(crate::format::expand(core, &ctx, t))
            }
            (t, _) => t.clone(),
        };
        match make_commands(template.as_deref(), &answers) {
            Err(error) => outside::queue_error(core, Some(client), &error),
            Ok(actions) => match self.item {
                None => outside::run_actions(
                    core,
                    Some(client),
                    crate::command::queue::Origin::default(),
                    actions,
                ),
                Some(item) => outside::insert_after_id(core, item, actions),
            },
        }
        if !done {
            return PromptNext::Keep;
        }
        self.close(core)
    }

    fn close(&mut self, core: &mut Core) -> PromptNext {
        if let Some(item) = self.item.take() {
            outside::continue_item(core, item);
        }
        PromptNext::Close
    }
}

/// cmd_command_prompt_exec.
pub fn prompt(
    core: &mut Core,
    run: &mut dyn Run,
    client: ClientId,
    r: &at_language::CommandPrompt,
) -> CmdResult {
    if outside::prompt_active(core, client) {
        return CmdResult::Normal;
    }
    let wait = !r.background && !r.incremental;
    let kind = match r.prompt_type.as_deref() {
        None => 0,
        Some(t) => match outside::prompt_type(t) {
            Some(k) => k,
            None => {
                run.error(&format!("unknown type: {t}"));
                return CmdResult::Error;
            }
        },
    };
    let prompts = prompts(r);
    let first = prompts[0].clone();
    let flags = prompt_flags(r);
    let mut asking = Asking {
        item: wait.then(|| run.id()),
        template: r.template.clone(),
        expand: r.template_is_format,
        target: run.target(),
        origin: outside::origin(core, run),
        flags,
        prompts,
        current: 0,
        answers: Vec::new(),
    };
    outside::prompt_set(
        core,
        client,
        run.target(),
        &first.prompt,
        &first.input,
        flags,
        kind,
        Box::new(move |core, client, s, done| asking.input(core, client, s, done)),
    );
    if wait {
        CmdResult::Wait
    } else {
        CmdResult::Normal
    }
}

/// The name confirm's default prompt gives an action.
pub fn action_name(action: &Action) -> String {
    match action {
        Action::Request(r) => at_language::command_name(r).unwrap_or("").to_string(),
        Action::Handler(name) => name.to_string(),
        Action::Sequence(actions) => actions.first().map(action_name).unwrap_or_default(),
    }
}

/// confirm's key: -c's one printable character, else `y`.
pub fn confirm_key(given: Option<&str>) -> Result<char, ()> {
    match given {
        None => Ok('y'),
        Some(k) => {
            let b = k.as_bytes();
            if b.len() == 1 && b[0] > 31 && b[0] < 127 {
                Ok(b[0] as char)
            } else {
                Err(())
            }
        }
    }
}

/// Whether an answer confirms (cmd_confirm_before_callback): the key, or Enter with -y.
pub fn confirms(answer: &str, key: char, default_yes: bool) -> bool {
    match answer.chars().next() {
        Some(c) if c == key => true,
        Some('\r') => default_yes,
        _ => false,
    }
}

/// cmd_confirm_before_exec.
pub fn confirm(
    core: &mut Core,
    run: &mut dyn Run,
    client: ClientId,
    r: &at_language::CommandConfirm,
) -> CmdResult {
    let Some(a) = r.action.as_ref() else {
        run.error("no command");
        return CmdResult::Error;
    };
    let action = match super::key::action_from(core, a) {
        Ok(Some(action)) => action,
        Ok(None) => {
            run.error("no command");
            return CmdResult::Error;
        }
        Err(cause) => {
            run.error(&cause);
            return CmdResult::Error;
        }
    };
    let wait = !r.background;
    let Ok(key) = confirm_key(r.confirm_key.as_deref()) else {
        run.error("invalid confirm key");
        return CmdResult::Error;
    };
    let prompt = match &r.prompt {
        Some(p) => format!("{p} "),
        None => format!("Confirm '{}'? ({key}/n) ", action_name(&action)),
    };
    let item = wait.then(|| run.id());
    let asker = run.client();
    let default_yes = r.default_yes;
    let mut action = Some(action);
    let on_input = Box::new(
        move |core: &mut Core, c: ClientId, s: Option<&str>, _done: bool| {
            let mut retcode = 1;
            let yes =
                !outside::client_dead(core, c) && s.is_some_and(|s| confirms(s, key, default_yes));
            if yes {
                retcode = 0;
                if let Some(action) = action.take() {
                    match item {
                        None => outside::run_actions(
                            core,
                            Some(c),
                            crate::command::queue::Origin::default(),
                            vec![action],
                        ),
                        Some(id) => outside::insert_after_id(core, id, vec![action]),
                    }
                }
            }
            if let Some(id) = item {
                if let Some(asker) = asker.filter(|a| outside::client_detached(core, *a)) {
                    outside::set_client_retval(core, asker, retcode);
                }
                outside::continue_item(core, id);
            }
            PromptNext::Close
        },
    );
    outside::prompt_set(
        core,
        client,
        run.target(),
        &prompt,
        "",
        PromptFlags {
            single: true,
            ..Default::default()
        },
        0,
        on_input,
    );
    if wait {
        CmdResult::Wait
    } else {
        CmdResult::Normal
    }
}

/// One command's line as `command list` prints it: the fields -F reads.
#[derive(Debug, PartialEq, Eq)]
pub struct Listed {
    pub name: String,
    pub noun: String,
    pub verb: String,
    pub alias: String,
    pub old_names: String,
    pub usage: String,
}

/// cmd_list_single_command's fields: by the name it is spoken by, with the names it is still
/// found by (its old tmux name and alias, which the registry keeps).
pub fn listed(core: &Core, command: &at_language::words::Command, spoken: &str) -> Listed {
    let mut words = command.name.split(' ');
    let (first, second) = (words.next().unwrap_or(""), words.next());
    let (noun, verb) = match second {
        Some(verb) => (first.to_string(), verb.to_string()),
        None => (String::new(), String::new()),
    };
    let entry = second.and_then(|verb| core.registry.find(first, verb));
    let alias = entry.and_then(|e| e.alias).unwrap_or("").to_string();
    let old_names = match entry.and_then(|e| e.old_name) {
        None => alias.clone(),
        Some(old) if old == spoken => alias.clone(),
        Some(old) if !alias.is_empty() => format!("{old}, {alias}"),
        Some(old) => old.to_string(),
    };
    Listed {
        name: spoken.to_string(),
        noun,
        verb,
        alias,
        old_names,
        usage: command.usage.to_string(),
    }
}

/// The default line (`#{command_list_name}#{?command_list_old_names, (...),}
/// #{command_list_usage}`), built without formats.
pub fn default_line(l: &Listed) -> String {
    if l.old_names.is_empty() {
        format!("{} {}", l.name, l.usage)
    } else {
        format!("{} ({}) {}", l.name, l.old_names, l.usage)
    }
}

/// cmd_list_keys_commands: every command (and each other spelling of it), or the one the
/// words name.
pub fn list(core: &Core, run: &mut dyn Run, r: &at_language::CommandList) -> CmdResult {
    let print = |core: &Core, run: &mut dyn Run, l: Listed| {
        let line = match &r.format {
            None => default_line(&l),
            Some(template) => {
                let extra = [
                    ("command_list_name", l.name.clone()),
                    ("command_list_noun", l.noun.clone()),
                    ("command_list_verb", l.verb.clone()),
                    ("command_list_alias", l.alias.clone()),
                    ("command_list_old_names", l.old_names.clone()),
                    ("command_list_usage", l.usage.clone()),
                ];
                outside::expand_with(core, run, &extra, template)
            }
        };
        if !line.is_empty() {
            run.print(&line);
        }
    };

    let joined = r.command.join(" ");
    let Some(text) = (!r.command.is_empty()).then_some(joined.as_str()) else {
        for command in at_language::words::COMMANDS {
            print(core, run, listed(core, command, command.name));
            for spelling in outside::spellings(command.name) {
                if spelling != command.name {
                    print(core, run, listed(core, command, spelling));
                }
            }
        }
        return CmdResult::Normal;
    };

    let words = at_language::words::split(text).unwrap_or_default();
    let n = words.len().min(3);
    let found = outside::find_words(&words[..n]).and_then(|(command, used)| {
        if used != words.len() {
            Err(format!(
                "unknown command: {}",
                words.first().map(String::as_str).unwrap_or("")
            ))
        } else {
            Ok((command, used))
        }
    });
    match found {
        Ok((command, 1)) => print(core, run, listed(core, command, command.name)),
        Ok((command, used)) => print(core, run, listed(core, command, &words[..used].join(" "))),
        Err(cause) => {
            run.error(&cause);
            return CmdResult::Error;
        }
    }
    CmdResult::Normal
}

/// A prompt type's number by -T, or the error.
fn kind(run: &mut dyn Run, given: Option<&str>) -> Result<Option<u32>, ()> {
    match given {
        None => Ok(None),
        Some(t) => match outside::prompt_type(t) {
            Some(k) => Ok(Some(k)),
            None => {
                run.error(&format!("invalid type: {t}"));
                Err(())
            }
        },
    }
}

/// cmd_show_prompt_history_exec, showing: each type's history (or one type's), numbered.
pub fn history(core: &Core, run: &mut dyn Run, prompt_type: Option<&str>) -> CmdResult {
    let Ok(only) = kind(run, prompt_type) else {
        return CmdResult::Error;
    };
    let kinds: Vec<u32> = match only {
        Some(k) => vec![k],
        None => (0..outside::PROMPT_TYPES.len() as u32).collect(),
    };
    for k in kinds {
        run.print(&format!("History for {}:\n", outside::prompt_type_name(k)));
        for (i, line) in outside::prompt_history(core, k).iter().enumerate() {
            run.print(&format!("{}: {line}", i + 1));
        }
        run.print("");
    }
    CmdResult::Normal
}

/// The same, clearing.
pub fn clear_history(core: &mut Core, run: &mut dyn Run, prompt_type: Option<&str>) -> CmdResult {
    let Ok(only) = kind(run, prompt_type) else {
        return CmdResult::Error;
    };
    outside::clear_prompt_history(core, only);
    CmdResult::Normal
}

/// The client -t names, or the current one (CMD_CLIENT_TFLAG), said if none.
fn target_client(
    core: &Core,
    item: &mut Item,
    target: Option<&at_language::Target>,
) -> Option<ClientId> {
    crate::command::find::client(core, item, target, false)
}

fn exec_prompt(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(Request::CommandPrompt(r)) = outside::request(item).cloned() else {
        return CmdResult::Error;
    };
    let Some(client) = target_client(core, item, r.target.as_ref()) else {
        return CmdResult::Error;
    };
    item.target_client = Some(client);
    prompt(core, item, client, &r)
}

fn exec_confirm(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(Request::CommandConfirm(r)) = outside::request(item).cloned() else {
        return CmdResult::Error;
    };
    let Some(client) = target_client(core, item, r.target.as_ref()) else {
        return CmdResult::Error;
    };
    item.target_client = Some(client);
    confirm(core, item, client, &r)
}

fn exec_list(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(Request::CommandList(r)) = outside::request(item).cloned() else {
        return CmdResult::Error;
    };
    list(core, item, &r)
}

fn exec_history(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(Request::CommandHistory(r)) = outside::request(item).cloned() else {
        return CmdResult::Error;
    };
    history(core, item, r.prompt_type.as_deref())
}

fn exec_clear_history(core: &mut Core, item: &mut Item) -> CmdResult {
    let Some(Request::CommandClearHistory(r)) = outside::request(item).cloned() else {
        return CmdResult::Error;
    };
    clear_history(core, item, r.prompt_type.as_deref())
}

pub static PROMPT: CommandEntry = CommandEntry {
    piece: "sessions",
    noun: "command",
    verb: "prompt",
    old_name: Some("command-prompt"),
    alias: None,
    usage: "[-1beFiklN] [-I inputs] [-p prompts] [-t target-client] [-T prompt-type] [template]",
    target: TargetKind::Client,
    flags: 0,
    exec: exec_prompt,
};

pub static CONFIRM: CommandEntry = CommandEntry {
    piece: "sessions",
    noun: "command",
    verb: "confirm",
    old_name: Some("confirm-before"),
    alias: Some("confirm"),
    usage: "[-by] [-c confirm-key] [-p prompt] [-t target-client] command",
    target: TargetKind::Client,
    flags: 0,
    exec: exec_confirm,
};

pub static LIST: CommandEntry = CommandEntry {
    piece: "sessions",
    noun: "command",
    verb: "list",
    old_name: Some("list-commands"),
    alias: Some("lscm"),
    usage: "[-F format] [command]",
    target: TargetKind::None,
    flags: outside::START_SERVER | outside::AFTER_HOOK,
    exec: exec_list,
};

pub static HISTORY: CommandEntry = CommandEntry {
    piece: "sessions",
    noun: "command",
    verb: "history",
    old_name: Some("show-prompt-history"),
    alias: Some("showphist"),
    usage: "[-T prompt-type]",
    target: TargetKind::None,
    flags: outside::AFTER_HOOK,
    exec: exec_history,
};

pub static CLEAR_HISTORY: CommandEntry = CommandEntry {
    piece: "sessions",
    noun: "command",
    verb: "clear-history",
    old_name: Some("clear-prompt-history"),
    alias: Some("clearphist"),
    usage: "[-T prompt-type]",
    target: TargetKind::None,
    flags: outside::AFTER_HOOK,
    exec: exec_clear_history,
};

pub fn register(registry: &mut crate::registry::Registry) -> Result<(), String> {
    for entry in [&PROMPT, &CONFIRM, &LIST, &HISTORY, &CLEAR_HISTORY] {
        registry.command("sessions", entry)?;
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::commands::outside::testing::{core, Collect};

    #[test]
    fn prompts_split_with_their_inputs() {
        let r = at_language::CommandPrompt {
            prompts: Some("Name,Index".into()),
            inputs: Some("a".into()),
            ..Default::default()
        };
        assert_eq!(
            prompts(&r),
            [
                Prompt {
                    prompt: "Name ".into(),
                    input: "a".into()
                },
                Prompt {
                    prompt: "Index ".into(),
                    input: "".into()
                }
            ]
        );
        let r = at_language::CommandPrompt::default();
        assert_eq!(
            prompts(&r),
            [Prompt {
                prompt: ":".into(),
                input: "".into()
            }]
        );
        let r = at_language::CommandPrompt {
            prompts: Some("a,b".into()),
            inputs: Some("x,y".into()),
            literal_inputs: true,
            ..Default::default()
        };
        assert_eq!(
            prompts(&r),
            [Prompt {
                prompt: "a,b".into(),
                input: "x,y".into()
            }]
        );
    }

    #[test]
    fn a_template_prompts_with_its_command_name() {
        let r = at_language::CommandPrompt {
            template: Some("tab rename '%%'".into()),
            ..Default::default()
        };
        assert_eq!(prompts(&r)[0].prompt, "(tab rename) ");
    }

    #[test]
    fn the_first_flag_given_is_the_prompts_kind() {
        let r = at_language::CommandPrompt {
            one_key: true,
            numeric: true,
            ..Default::default()
        };
        assert_eq!(
            prompt_flags(&r),
            PromptFlags {
                single: true,
                ..Default::default()
            }
        );
        let r = at_language::CommandPrompt {
            key_name: true,
            on_change: true,
            ..Default::default()
        };
        assert_eq!(
            prompt_flags(&r),
            PromptFlags {
                key: true,
                ..Default::default()
            }
        );
    }

    #[test]
    fn confirm_keys_and_answers() {
        assert_eq!(confirm_key(None), Ok('y'));
        assert_eq!(confirm_key(Some("q")), Ok('q'));
        assert_eq!(confirm_key(Some("qq")), Err(()));
        assert_eq!(confirm_key(Some("\t")), Err(()));
        assert!(confirms("y", 'y', false));
        assert!(!confirms("n", 'y', true));
        assert!(confirms("\r", 'y', true));
        assert!(!confirms("\r", 'y', false));
        assert!(!confirms("", 'y', true));
    }

    #[test]
    fn a_confirm_of_an_unknown_handler_is_refused() {
        let mut core = core();
        let mut run = Collect::default();
        let r = at_language::CommandConfirm {
            action: Some(Box::new(at_language::Action {
                action: Some(at_language::action::Action::Handler("nope".into())),
            })),
            ..Default::default()
        };
        assert_eq!(
            confirm(&mut core, &mut run, ClientId(1), &r),
            CmdResult::Error
        );
        assert_eq!(run.errors, ["unknown handler: nope"]);
    }

    #[test]
    fn list_names_each_command_with_its_old_names_and_usage() {
        let mut core = core();
        register(&mut core.registry).unwrap();
        let mut run = Collect::default();
        let r = at_language::CommandList {
            command: vec!["command".into(), "list".into()],
            ..Default::default()
        };
        assert_eq!(list(&core, &mut run, &r), CmdResult::Normal);
        let usage = at_language::words::command("command list").unwrap().usage;
        assert_eq!(
            run.printed,
            [format!("command list (list-commands, lscm) {usage}")]
        );

        let mut run = Collect::default();
        list(&core, &mut run, &at_language::CommandList::default());
        assert!(run.printed.len() >= at_language::words::COMMANDS.len());
        assert!(
            run.printed.iter().any(|l| l.starts_with("channel signal ")),
            "spellings are listed"
        );
    }

    #[test]
    fn list_of_unknown_or_extra_words_is_an_error() {
        let core = core();
        let mut run = Collect::default();
        let r = at_language::CommandList {
            command: vec!["nosuch".into()],
            ..Default::default()
        };
        assert_eq!(list(&core, &mut run, &r), CmdResult::Error);
        assert_eq!(run.errors, ["unknown command: nosuch"]);
        let mut run = Collect::default();
        let r = at_language::CommandList {
            command: vec!["command".into(), "list".into(), "extra".into()],
            ..Default::default()
        };
        list(&core, &mut run, &r);
        assert_eq!(run.errors, ["unknown command: command"]);
    }

    #[test]
    fn an_unknown_history_type_is_invalid() {
        let mut core = core();
        let mut run = Collect::default();
        assert_eq!(history(&core, &mut run, Some("nope")), CmdResult::Error);
        assert_eq!(
            clear_history(&mut core, &mut run, Some("nope")),
            CmdResult::Error
        );
        assert_eq!(run.errors, ["invalid type: nope", "invalid type: nope"]);
    }
}
