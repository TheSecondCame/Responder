document.addEventListener('DOMContentLoaded', function () {
    const notyf = new Notyf({
        duration: 2000,
        position: {
            x: 'center',
            y: 'bottom',
        }
    });

    const maxTeams = 4;
    const addTeamBtn = document.getElementById('addTeamBtn');
    const teamContainer = document.getElementById('teamContainer');
    const newComForm = document.getElementById('newComForm');
    if (!newComForm || !addTeamBtn || !teamContainer) return;

    let teamCount = parseInt(newComForm.getAttribute('data-initial-team-count') || '0', 10) || 0;

    addTeamBtn.addEventListener('click', function () {
        if (teamCount < maxTeams) {
            teamCount++;

            const newRow = document.createElement('tr');
            const newCell = document.createElement('td');
            const teamInput = document.createElement('input');
            teamInput.type = 'text';
            teamInput.name = `teamName${teamCount}`;
            teamInput.classList.add('form-control', 'form-control-sm');
            teamInput.placeholder = `请输入第 ${teamCount} 个队伍名称`;
            teamInput.autocomplete = 'off';
            teamInput.required = true;

            const newCell0 = document.createElement('td');
            const b = document.createElement('b');
            b.textContent = String(teamCount);
            newCell0.appendChild(b);

            const newCell2 = document.createElement('td');
            const key = 65 + teamCount - 1;
            const kbd = document.createElement('kbd');
            kbd.className = 'r-kbd';
            kbd.textContent = String.fromCharCode(key);
            newCell2.appendChild(kbd);

            newCell.appendChild(teamInput);
            newRow.appendChild(newCell0);
            newRow.appendChild(newCell);
            newRow.appendChild(newCell2);
            teamContainer.appendChild(newRow);
            teamInput.focus();
        } else {
            notyf.error('最多只能添加 4 个队伍');
        }
    });

    newComForm.addEventListener('submit', function (event) {
        event.preventDefault();
        newComForm.classList.remove('was-validated');

        if (newComForm.checkValidity() === false) {
            event.stopPropagation();
        }

        newComForm.classList.add('was-validated');

        if (newComForm.checkValidity() === true) {
            if (teamCount < 2) {
                event.stopPropagation();
                notyf.error('请至少添加 2 个队伍');
                return;
            }
            newComForm.submit();
        }
    });
});
